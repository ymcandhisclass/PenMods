// SPDX-License-Identifier: GPL-3.0-only
/*
 * Copyright (C) 2022-present, PenUniverse.
 * This file is part of the PenMods open source project.
 */

#pragma once

namespace mod::filemanager {

class ExternalPlayer : public QObject, public Singleton<ExternalPlayer> {
    Q_OBJECT

    Q_PROPERTY(QString path READ getOpeningPath NOTIFY mediaChanged);
    Q_PROPERTY(QString title READ getTitle NOTIFY mediaChanged);
    Q_PROPERTY(QString subtitlePath READ getSubtitlePath NOTIFY mediaChanged);

    /// 内嵌播放器（QML 插件）是否已部署。QML 页面据此决定加载哪套界面：
    /// 没有插件时退回"拉起 mpv + 占位页"的老行为。
    Q_PROPERTY(bool hasEmbeddedPlayer READ hasEmbeddedPlayer CONSTANT)

    /// 三代播放页按请求号丢弃过期回调（旧页面/已关闭页面的 Loader 错误不得再拉起 MPV）。
    Q_PROPERTY(uint requestId READ requestId NOTIFY mediaChanged)
    Q_PROPERTY(bool fallbackActive READ fallbackActive NOTIFY fallbackChanged)
    Q_PROPERTY(QString fallbackError READ fallbackError NOTIFY fallbackChanged)

public:
    Q_INVOKABLE void open(const QString& path);

    /// 二代播放页的旧入口：按当前请求回退，等价于带 mRequestId 的重载。
    Q_INVOKABLE bool fallbackToMpv();
    Q_INVOKABLE bool fallbackToMpv(uint requestId, const QString& reason, double position = 0);
    Q_INVOKABLE void close(uint requestId);

    [[nodiscard]] QString getOpeningPath() const;
    [[nodiscard]] QString getTitle() const;
    [[nodiscard]] QString getSubtitlePath() const;
    [[nodiscard]] bool    hasEmbeddedPlayer() const;
    [[nodiscard]] uint    requestId() const { return mRequestId; }
    [[nodiscard]] bool    fallbackActive() const { return mFallbackActive; }
    [[nodiscard]] QString fallbackError() const { return mFallbackError; }

signals:
    void mediaChanged();
    void fallbackChanged();

private:
    friend Singleton<ExternalPlayer>;
    explicit ExternalPlayer();

    QString mOpeningPath;
    QString mFallbackError;
    uint    mRequestId         = 0;
    bool    mOpen              = false;
    bool    mFallbackAttempted = false;
    bool    mFallbackActive    = false;
};

} // namespace mod::filemanager
