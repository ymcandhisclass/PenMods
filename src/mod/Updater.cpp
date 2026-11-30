// SPDX-License-Identifier: GPL-3.0-only
/*
 * Copyright (C) 2022-present, PenUniverse.
 * This file is part of the PenMods open source project.
 */

#include "Updater.h"
#include "UpdateRelease.h"

#include "base/YPointer.h"

#include "common/Event.h"
#include "common/Utils.h"
#include "common/util/System.h"
#include "mod/Config.h"
#include "mod/UpdateCenter.h"
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTimer>
#include <QJsonDocument>
#include <QUrl>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QQmlContext>
#include <QSaveFile>
#include <QStorageInfo>
#include <tuple>

#define UH_TEMP_PATH "/tmp/modupdate/"

#if PL_BUILD_YDP02X
#define UH_MAIN_URL "https://cdn.jsdelivr.net/gh/lyrecoul/penmods-ota@main/updates.json"
#else
#define UH_MAIN_URL ""
#endif

namespace mod {
namespace {
bool validSource(const QString& text);
}

namespace {
// 三代替换件（libPenMods.{so,Resources.so}）里由 get_penmods_build_platform() 写入的标记：
// 通过扫描 ELF 尾部字符串判断资源/主库是否为本平台构建，避免把二代包刷进三代设备。
// PORT-CHECK: main 的更新流程已改为 UpdateCenter 统一下载/安装，此校验的挂载点应在
// UpdateCenter 安装前（src/mod/UpdateCenter.cpp，不在本文件范围），当前仅供参考/后续接入。
[[maybe_unused]] bool isThirdGenerationLibrary(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const QByteArray header = file.read(20);
    if (header.size() != 20
        || header.left(4)
               != QByteArray(
                   "\x7f"
                   "ELF",
                   4
               )
        || header[4] != 2 || header[5] != 1 || header[16] != 3 || header[17] != 0
        || static_cast<unsigned char>(header[18]) != 183 || header[19] != 0)
        return false;
    const QByteArray marker("PenMods.Platform=YDP03X");
    QByteArray       tail;
    while (!file.atEnd()) {
        tail += file.read(65536);
        if (tail.contains(marker)) return true;
        tail = tail.right(marker.size() - 1);
    }
    return false;
}
} // namespace

Updater::Updater() : Logger("Updater") {
    connect(&Event::getInstance(), &Event::uiCompleted, this, &Updater::onUiCompleted);
    connect(&Event::getInstance(), &Event::beforeUiInitialization, [this](QQuickView& view, QQmlContext* context) {
        context->setContextProperty("updater", this);
    });
}

QString Version::toString() const {
    return QString("%1.%2.%3").arg(QString::number(mMajor), QString::number(mMinor), QString::number(mRevision));
}

uint32 Version::toNumber() const { return mMajor * 100 + mMinor * 10 + mRevision; }

bool Version::operator==(const Version b) const {
    return mMajor == b.mMajor && mMinor == b.mMinor && mRevision == b.mRevision;
}

bool Version::operator>(const Version b) const {
    return std::tie(mMajor, mMinor, mRevision) > std::tie(b.mMajor, b.mMinor, b.mRevision);
}

bool Version::operator<(const Version b) const { return b > *this; }

QString Updater::_cachePath() const { return QDir(util::getStateDirectory()).filePath("ota-manifest.json"); }

bool Updater::_restoreManifest() { return !mCachedManifest.isEmpty() && _parseManifest(mCachedManifest); }

bool Updater::_loadManifestCache() {
    QFile file(_cachePath());
    if (!file.open(QIODevice::ReadOnly) || file.size() > 2 * 1024 * 1024) return false;
    try {
        const auto cache = json::parse(file.readAll().toStdString());
        if (cache.at("source").get<std::string>() != manifestUrl().toStdString()) return false;
        const auto data = QByteArray::fromStdString(cache.at("manifest").dump());
        const auto time = QDateTime::fromSecsSinceEpoch(cache.at("saved_at").get<qint64>()).toLocalTime();
        if (data.size() > 1024 * 1024 || !_parseManifest(data)) return false;
        mCachedManifest  = data;
        mCacheTime       = time.toString("yyyy-MM-dd HH:mm");
        mCacheFetchedAt  = time;
        mSourceConnected = false;
        mSourceStatus    = "使用已缓存的更新清单";
        emit sourceStatusChanged();
        emit manifestReady(data);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

void Updater::_saveManifestCache(const QByteArray& data) {
    mCachedManifest  = data;
    const auto now   = QDateTime::currentDateTime();
    mCacheTime       = now.toString("yyyy-MM-dd HH:mm");
    mCacheFetchedAt  = now;
    const json cache = {
        {"source",   manifestUrl().toStdString()    },
        {"saved_at", now.toSecsSinceEpoch()         },
        {"manifest", json::parse(data.toStdString())}
    };
    const auto bytes = QByteArray::fromStdString(cache.dump());
    QSaveFile  file(_cachePath());
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        warn("Cannot persist OTA manifest cache; keeping the in-memory copy");
    emit manifestReady(data);
}

void Updater::ensureChecked() {
    if (mBusy || hasManifest() || mCheckCancelled) return;
    if (!mCacheAttempted) {
        mCacheAttempted = true;
        if (_loadManifestCache()) return;
    }
    check();
}

void Updater::cancelCheck() {
    if (!mBusy || mDownloading) return;
    ++mRequestSeq;
    mCandidates.clear();
    if (mReply) {
        auto* reply = mReply.data();
        mReply.clear();
        disconnect(reply, nullptr, this, nullptr);
        reply->abort();
        reply->manager()->deleteLater();
    }
    const bool restored = _restoreManifest();
    mCheckCancelled     = !restored;
    mSourceConnected    = false;
    mSourceStatus       = restored ? "检测已取消，保留缓存清单" : "检测已取消";
    _finishRequest(restored ? mInfo.mOtaStatus : LATEST_VERSION);
}

void Updater::check() {
    if (mBusy) return;
    auto power = PEN_CALL(uint32, "_ZN15YBatteryManager5powerEv", void*)(YPointer<YBatteryManager>::getInstance());
    if (power < 10) {
        _setOtaStatus(ERROR_LOW_BATTERY);
        return;
    }
    _cleanupTemp();
    ++mRequestSeq;
    mCheckCancelled = false;
    mDownloading    = false;
    mBusy           = true;
    mPreferredProxy.clear();
    // 三代没有内置默认源（UH_MAIN_URL 为空）：只登记用户配置的清单地址，避免对空 URL 发请求。
    mCandidates.clear();
    if (const QString defaultUrl = QStringLiteral(UH_MAIN_URL); !defaultUrl.isEmpty()) mCandidates = _sources(defaultUrl);
    if (!manifestUrl().isEmpty()) mCandidates.prepend(manifestUrl());
    mCandidates.removeDuplicates();
    _setOtaStatus(CHECKING);
    _requestNext();
}

bool Updater::_parseManifest(const QByteArray& data) {
    try {
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(data, &parseError);
        const auto manifest = document.object();
        if (parseError.error != QJsonParseError::NoError || manifest.value("status").toInt() != 200)
            throw std::runtime_error("Invalid manifest");
        const auto allReleases = manifest.value("versions").toArray();
        QJsonArray releases    = allReleases;
#if PL_BUILD_YDP03X
        {
            // 三代清单可能混排多平台的包：只保留本平台条目（无 platform 字段的旧清单照旧接受）。
            QJsonArray platformReleases;
            for (const auto& value : allReleases) {
                const auto entry    = value.toObject();
                const auto platform = entry.value("platform").toString(manifest.value("platform").toString());
                if (!platform.isEmpty() && platform != "YDP03X") continue;
                platformReleases.append(value);
            }
            releases = platformReleases;
        }
#endif
        if (releases.isEmpty()) throw std::runtime_error("Empty version list");
        for (const auto& value : releases) {
            const auto entry = value.toObject();
            if (updates::versionString(entry.value("version")).isEmpty()
                || (entry.contains("next") && updates::versionString(entry.value("next")).isEmpty())
                || updates::buildNumber(entry) < 0)
                throw std::runtime_error("Invalid release version or build");
            const double size = entry.value("size").toDouble(-1);
            if (size <= 0 || size > 256 * 1024 * 1024 || std::floor(size) != size || !entry.value("note").isString()
                || !validSource(entry.value("download").toString())
                || !QRegularExpression("^[0-9a-fA-F]{32}$").match(entry.value("md5").toString()).hasMatch())
                throw std::runtime_error("Invalid update metadata");
        }
        const auto target = updates::selectTarget(releases, mSelfVersion.toString(), UPDATE_BUILD);
        if (target.isEmpty()) throw std::runtime_error("Missing target release");
        mLatestObject = json::parse(QJsonDocument(target).toJson(QJsonDocument::Compact).toStdString());
        _setLatestVersion(updates::versionString(target.value("version")));
        if (updates::newer(target, mSelfVersion.toString(), UPDATE_BUILD)) {
            const auto avail = QStorageInfo(UH_TEMP_PATH).bytesAvailable();
            const qint64 bytes = qint64(target.value("size").toDouble());
            if (avail == -1 || avail < bytes) {
                error("Checking for updates stalled: No enough space(2).");
                _setOtaStatus(ERROR_NO_ENOUGH_MEMORY);
                return true;
            }
            _setUpdateNote(target.value("note").toString());
            _setUpdatePackSize(double(bytes) / 1024.0 / 1024.0);
            info("New release({}, build {}) found!", mInfo.mLatestStr.toStdString(), updates::buildNumber(target));
            _setOtaStatus(HAS_NEW_VERSION);
        } else {
            info("Already the latest release.");
            _setOtaStatus(LATEST_VERSION);
        }
    } catch (const std::exception& e) {
        error("An error occurred while parsing the version information.");
        error(e.what());
        return false;
    }
    return true;
}

Updater::UpdateInfo& Updater::getInfo() { return mInfo; }

void Updater::download() { UpdateCenter::getInstance().downloadComponent("core"); }

namespace {
const QStringList& otaProxies() {
    static const QStringList proxies =
        {"https://gh-proxy.com/", "https://ghproxy.net/", "https://gh-proxy.org/", "https://githubproxy.cc/"};
    return proxies;
}
bool validSource(const QString& text) {
    const QUrl url(text, QUrl::StrictMode);
    return text.size() <= 2048 && url.isValid() && url.scheme() == "https" && !url.host().isEmpty()
        && url.userInfo().isEmpty() && !url.hasFragment();
}
} // namespace

QString Updater::manifestUrl() const {
    return QString::fromStdString(Config::getInstance().read("updater").value("manifest_url", ""));
}

QString Updater::githubProxy() const {
    return QString::fromStdString(Config::getInstance().read("updater").value("github_proxy", ""));
}

bool Updater::saveSources(QString manifest, QString proxy) {
    if (mBusy || UpdateCenter::getInstance().busy()) return false;
    manifest = manifest.trimmed();
    proxy    = proxy.trimmed();
    if ((!manifest.isEmpty() && !validSource(manifest))
        || (!proxy.isEmpty() && (!validSource(proxy) || QUrl(proxy).hasQuery())))
        return false;
    if (!proxy.isEmpty() && !proxy.endsWith('/')) proxy += '/';
    const bool sourceChanged = manifest != manifestUrl();
    auto       config        = Config::getInstance().read("updater");
    config["manifest_url"]   = manifest.toStdString();
    config["github_proxy"]   = proxy.toStdString();
    if (!Config::getInstance().write("updater", std::move(config))) return false;
    mPreferredProxy.clear();
    if (sourceChanged) {
        mCachedManifest.clear();
        mCacheTime.clear();
        mCacheFetchedAt = {};
        mCacheAttempted = false;
        mLatestObject   = json();
    }
    mCheckCancelled  = false;
    mSourceConnected = false;
    mSourceStatus.clear();
    emit settingsChanged();
    emit sourceStatusChanged();
    emit stateChanged();
    return true;
}

QStringList Updater::_sources(const QString& original) const {
    QString       github = original;
    const QString cdn    = "https://cdn.jsdelivr.net/gh/";
    if (original.startsWith(cdn)) {
        const auto path  = original.mid(cdn.size());
        const int  at    = path.indexOf('@');
        const int  slash = path.indexOf('/', at);
        if (at > 0 && slash > at)
            github = "https://raw.githubusercontent.com/" + path.left(at) + "/" + path.mid(at + 1, slash - at - 1)
                   + path.mid(slash);
    }
    QStringList result;
    const QUrl  url(github);
    if (url.host() == "raw.githubusercontent.com" || url.host() == "github.com") {
        QStringList proxies = otaProxies();
        if (!githubProxy().isEmpty()) proxies.prepend(githubProxy());
        if (!mPreferredProxy.isEmpty()) proxies.prepend(mPreferredProxy);
        for (const auto& proxy : proxies) result.append(proxy + github);
        result.append(github);
    }
    result.append(original);
    result.removeDuplicates();
    return result;
}

void Updater::_finishRequest(UpdateStatus status) {
    mBusy = false;
    _setOtaStatus(status);
    emit sourceStatusChanged();
}

void Updater::_requestNext() {
    if (!mBusy) return;
    const auto sequence = mRequestSeq;
    mSourceConnected    = false;
    if (mCandidates.isEmpty()) {
        mSourceStatus       = "所有更新源均失败，请检查网络或设置自定义源";
        const bool restored = !mDownloading && _restoreManifest();
        _finishRequest(restored ? mInfo.mOtaStatus : (mDownloading ? DOWNLOAD_FAILED : ERROR_NO_CONNECTION));
        return;
    }
    const QString address = mCandidates.takeFirst();
    mSourceStatus         = QString("正在%1：%2（剩余 %3）")
                                .arg(mDownloading ? "下载" : "检查", QUrl(address).host())
                                .arg(mCandidates.size());
    emit sourceStatusChanged();
    info("OTA trying host {}", QUrl(address).host().toStdString());
    // Construct the network backend only after QCoreApplication exists.
    auto*           manager = new QNetworkAccessManager(this);
    QNetworkRequest request{QUrl(address)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    auto* reply = manager->get(request);
    mReply      = reply;
    reply->setReadBufferSize(64 * 1024);
    auto* idle = new QTimer(reply);
    idle->setSingleShot(true);
    idle->setInterval(15000);
    connect(idle, &QTimer::timeout, reply, &QNetworkReply::abort);
    idle->start();
    QTimer::singleShot(mDownloading ? 600000 : 20000, reply, &QNetworkReply::abort);
    auto file = std::make_shared<QFile>(mDownloading ? UH_TEMP_PATH "download.temp" : UH_TEMP_PATH "version_list.temp");
    const qint64 limit      = mDownloading ? mLatestObject["size"].get<qint64>() : 1024 * 1024;
    auto         localError = std::make_shared<bool>(!file->open(QIODevice::WriteOnly | QIODevice::Truncate));
    auto         consume    = [reply, file, limit, localError, idle]() {
        const auto bytes = reply->readAll();
        if (!bytes.isEmpty()) idle->start();
        if (file->size() + bytes.size() > limit) {
            reply->abort();
            return;
        }
        if (*localError || file->write(bytes) != bytes.size()) {
            *localError = true;
            reply->abort();
        }
    };
    connect(reply, &QNetworkReply::readyRead, this, consume);
    connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
        if (mDownloading && total > 0) _setDownloadProgress(int(received * 100 / total));
    });
    connect(
        reply,
        &QNetworkReply::finished,
        this,
        [this, reply, manager, file, localError, consume, address, limit, sequence]() {
            if (sequence != mRequestSeq || !mBusy) return;
            mReply.clear();
            consume();
            const bool flushed = file->flush();
            if (!flushed) *localError = true;
            const qint64 size = file->size();
            file->close();
            bool ok = !*localError && flushed && reply->error() == QNetworkReply::NoError
                   && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200;
            reply->deleteLater();
            manager->deleteLater();
            if (ok && mDownloading) {
                QFile              input(file->fileName());
                QCryptographicHash hash(QCryptographicHash::Md5);
                ok = size == limit && input.open(QIODevice::ReadOnly) && hash.addData(&input)
                  && hash.result().toHex() == QByteArray::fromStdString(mLatestObject["md5"]).toLower();
            } else if (ok) {
                QFile      input(file->fileName());
                const auto data = input.open(QIODevice::ReadOnly) ? input.readAll() : QByteArray();
                ok              = _parseManifest(data);
                if (ok) _saveManifestCache(data);
            }
            if (ok) {
                for (const auto& proxy : otaProxies())
                    if (address.startsWith(proxy)) mPreferredProxy = proxy;
                mSourceConnected = true;
                mSourceStatus    = QUrl(address).host();
                _finishRequest(mDownloading ? DOWNLOAD_FINISHED : mInfo.mOtaStatus);
            } else if (*localError && size <= limit) {
                mSourceStatus = "无法写入更新文件，请检查可用空间";
                _finishRequest(ERROR_NO_ENOUGH_MEMORY);
            } else {
                _setDownloadProgress(0);
                QTimer::singleShot(0, this, [this, sequence]() {
                    if (sequence == mRequestSeq && mBusy) _requestNext();
                });
            }
        }
    );
    if (*localError) reply->abort();
}

void Updater::install() { UpdateCenter::getInstance().restartNow(); }

void Updater::onUiCompleted() {

    _cleanupTemp();

    _setCurrentVersion(mSelfVersion.toString());
}

void Updater::_cleanupTemp() {
    QDir(UH_TEMP_PATH).mkpath(".");
    QFile::remove(QStringLiteral(UH_TEMP_PATH "version_list.temp"));
}

void Updater::_setCurrentVersion(QString verstr) {
    mInfo.mCurrentStr = std::move(verstr);
    emit stateChanged();
    PEN_CALL(void*, "_ZN14YUpdateManager23onCurrentVersionChangedEv", void*)(YPointer<YUpdateManager>::getInstance());
}

void Updater::_setLatestVersion(QString latest) {
    mInfo.mLatestStr = std::move(latest);
    emit stateChanged();
    PEN_CALL(void*, "_ZN14YUpdateManager22onTargetVersionChangedEv", void*)(YPointer<YUpdateManager>::getInstance());
}

void Updater::_setUpdateNote(QString note) {
    mInfo.mUpdateNote = std::move(note);
    emit stateChanged();
    PEN_CALL(void*, "_ZN14YUpdateManager19onUpdateNoteChangedEv", void*)(YPointer<YUpdateManager>::getInstance());
}

void Updater::_setUpdatePackSize(double size) {
    mInfo.mPackageSize = size;
#if PL_BUILD_YDP02X
    // 二代宿主：包体积藏在 YUpdateManagerPrivate 的固定偏移里。
    *(double*)(*((uint64*)YPointer<YUpdateManager>::getInstance() + 2) + 64LL) = dec(size, 1);
#endif
    emit stateChanged();
    PEN_CALL(void*, "_ZN14YUpdateManager20updateImgSizeChangedEv", void*)(YPointer<YUpdateManager>::getInstance());
}

void Updater::_setOtaStatus(UpdateStatus stat) {
    mInfo.mOtaStatus = stat;
    emit stateChanged();
    PEN_CALL(void*, "_ZN14YUpdateManager18onOtaStatusChangedEv", void*)(YPointer<YUpdateManager>::getInstance());
}

void Updater::_setDownloadProgress(int prog) {
    mInfo.mDownloadProgress = qBound(0, prog, 100);
#if PL_BUILD_YDP02X
    // The native getters are adjacent 12-byte functions; inline hooks would overlap.
    // 三代没有这两个宿主 getter 的偏移（改为 PEN_HOOK updateImgSize/downloadProgress 读取），写内存会踩坏宿主。
    auto* state = *reinterpret_cast<char**>(reinterpret_cast<char*>(YPointer<YUpdateManager>::getInstance()) + 16);
    *reinterpret_cast<int*>(state + 104) = static_cast<int>(mInfo.mDownloadProgress);
#endif
    emit stateChanged();
    PEN_CALL(void*, "_ZN14YUpdateManager25onDownloadProgressChangedEv", void*)(YPointer<YUpdateManager>::getInstance());
}

void Updater::_setInstallProgress(int prog) {
    mInfo.mInstallProgress = prog;
#if PL_BUILD_YDP02X
    auto* state = *reinterpret_cast<char**>(reinterpret_cast<char*>(YPointer<YUpdateManager>::getInstance()) + 16);
    *reinterpret_cast<int*>(state + 100) = prog;
#endif
    emit stateChanged();
    PEN_CALL(void*, "_ZN14YUpdateManager24onInstallProgressChangedEv", void*)(YPointer<YUpdateManager>::getInstance());
}

// ---------------------------------------------------------------------------
// YDP03X 兼容层：三代 QML（冻结的资源快照）把 updater 当作「设置源 + 检查 + 下载 + 安装」
// 的页面，读 source/sourceTitle/currentVersion/targetVersion/note/statusText/progress/
// canDownload/canInstall 并监听 stateChanged。实现全部落到 main 的清单模型上。
// ---------------------------------------------------------------------------

QString Updater::source() const {
    const auto manifest = manifestUrl();
    if (!manifest.isEmpty()) return manifest;
    return QString::fromStdString(Config::getInstance().read("updater").value("ydp03x_source", std::string()));
}

void Updater::setSource(const QString& value) {
    if (busy()) return;
    const auto address = value.trimmed();
    if (!address.isEmpty() && !validSource(address)) {
        showToast("请输入有效的更新清单网址", "#E9900C");
        return;
    }
    if (!saveSources(address, githubProxy())) {
        showToast("当前无法修改更新源，请稍后再试", "#E9900C");
        return;
    }
    // 兼容三代旧配置键：仍写回 ydp03x_source，便于回退到旧构建时读到自己设过的源。
    auto config             = Config::getInstance().read("updater");
    config["ydp03x_source"] = address.toStdString();
    Config::getInstance().write("updater", std::move(config));
    emit stateChanged();
}

QString Updater::statusText() const {
    if (source().isEmpty()) return QStringLiteral("未设置三代更新源");
    switch (mInfo.mOtaStatus) {
    case CHECKING:
        return QStringLiteral("正在检查更新");
    case HAS_NEW_VERSION:
        return QStringLiteral("有可用更新");
    case DOWNLOADING:
        return QStringLiteral("正在下载");
    case DOWNLOAD_FINISHED:
        return QStringLiteral("下载完成，可以安装");
    case MD5_CHECKING:
        return QStringLiteral("正在校验更新包");
    case INSTALLING:
        return QStringLiteral("正在安装");
    case INSTALL_SUCCESSFULLY:
        return QStringLiteral("安装完成，请重新启动应用");
    case LATEST_VERSION:
        return mInfo.mLatestStr.isEmpty() ? QStringLiteral("尚未检查") : QStringLiteral("已是最新版本");
    case ERROR_LOW_BATTERY:
        return QStringLiteral("电量不足");
    case ERROR_NO_ENOUGH_MEMORY:
        return QStringLiteral("可用空间不足");
    case ERROR_MD5_CHECK:
        return QStringLiteral("更新包校验失败");
    case DOWNLOAD_FAILED:
        return QStringLiteral("下载失败");
    case INSTALL_FAILED:
        return QStringLiteral("安装失败");
    default:
        return QStringLiteral("更新检查失败，请检查网络或更新清单");
    }
}

} // namespace mod

PEN_HOOK(QString, _ZN14YUpdateManager14currentVersionEv, uint64 self, void* a2) {
    return mod::Updater::getInstance().getInfo().mCurrentStr;
}

PEN_HOOK(QString, _ZN14YUpdateManager13targetVersionEv, uint64 self, void* a2) {
    return mod::Updater::getInstance().getInfo().mLatestStr;
}

PEN_HOOK(UpdateStatus, _ZN14YUpdateManager9otaStatusEv, uint64) {
    return mod::Updater::getInstance().getInfo().mOtaStatus;
}

PEN_HOOK(QString, _ZN14YUpdateManager10updateNoteEv, uint64 self, void* a2, void* a3) {
    return mod::Updater::getInstance().getInfo().mUpdateNote;
}

#if PL_BUILD_YDP03X
// YDP03X-only getters (the setting page reads these to show download/install state).
PEN_HOOK(double, _ZN14YUpdateManager13updateImgSizeEv, void* self) {
    return mod::Updater::getInstance().getInfo().mPackageSize;
}

PEN_HOOK(uint32, _ZN14YUpdateManager16downloadProgressEv, void* self) {
    return mod::Updater::getInstance().getInfo().mDownloadProgress;
}

PEN_HOOK(uint32, _ZN14YUpdateManager15installProgressEv, void* self) {
    return mod::Updater::getInstance().getInfo().mInstallProgress;
}
#endif

// Disabled Functions;

PEN_HOOK(void, _ZN14YUpdateManager7installEv, uint64 self) {}

PEN_HOOK(void, _ZN14YUpdateManager13downloadStartEv, uint64 self) {}

PEN_HOOK(void, _ZN14YUpdateManager13downloadPauseEv, uint64 self) {}

PEN_HOOK(void, _ZN14YUpdateManager14downloadResumeEv, uint64 self) {}

PEN_HOOK(bool, _ZN21YUpdateManagerPrivate25checkOtaOperateThreadFuncEv, uint64 self) { return false; }

PEN_HOOK(bool, _ZN21YUpdateManagerPrivate32checkInstallOtaOperateThreadFuncEv, uint64 self) { return false; }

PEN_HOOK(uint64, _ZN21YUpdateManagerPrivate15checkOtaInstallEv, uint64 self) { return 0; }

PEN_HOOK(void, _ZN21YUpdateManagerPrivate14checkOtaUpdateEv, uint64 self) {}

PEN_HOOK(void, _ZN21YUpdateManagerPrivate19onPowerStatusChangeEiRK7QString, void* self, void* a2, void* a3) {}
