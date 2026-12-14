#ifndef RIMEWRAPPER_H
#define RIMEWRAPPER_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <cstdint>

#include "RimeApiWrapper.h"
#include "common/service/Logger.h"

namespace mod::rime {

// Each editor keeps its own composition. Native sessions are allocated only
// when the editor first sends a pinyin key, and recovered after maintenance.
//
// librime stays the preferred engine. When no schema is installed it accepts
// keys but produces no preedit at all; in that case the built-in dictionary
// engine takes over so the system keyboard still composes pinyin. Both paths
// publish through the same properties, so QML cannot tell them apart.
class RimeWrapper : public QObject, private Logger {
    Q_OBJECT
    Q_PROPERTY(QString preeditText READ preeditText NOTIFY preeditTextChanged)
    Q_PROPERTY(QStringList candidates READ candidates NOTIFY candidatesChanged)
    Q_PROPERTY(QString schemaId READ schemaId WRITE setSchemaId NOTIFY schemaIdChanged)

public:
    explicit RimeWrapper(QObject* parent = nullptr);
    ~RimeWrapper();

    QString     preeditText() const;
    QStringList candidates() const;
    QString     schemaId() const;
    void        setSchemaId(const QString& schemaId);

    Q_INVOKABLE bool processKey(const QString& key);
    Q_INVOKABLE void selectCandidate(int index);
    Q_INVOKABLE void clear();

    static void globalInitialize();

signals:
    void preeditTextChanged();
    void candidatesChanged();
    void schemaIdChanged();
    void commitText(const QString& text);

private:
    bool validSession();
    bool ensureSession();
    void updateContext(bool deliverCommit = true);
    void publishState(const QString& preedit, const QStringList& candidates, const QString& commit = {});

    /// Built-in dictionary path, used when librime has no schema to compose
    /// with. It owns its own buffer and never touches a native session.
    bool processKeyBuiltin(int keycode);
    void refreshBuiltin();
    bool selectBuiltin(int index);
    static bool isPinyinKey(int keycode);

    bool     m_builtinMode       = false;
    uint64_t m_builtinGeneration = 0;
    QString  m_builtinKey;

    RimeSessionId m_sessionId     = 0;
    uint64_t      m_generation    = 0;
    uint64_t      m_stateRevision = 0;
    QString       m_schemaId;
    QString       m_appliedSchema;
    QString       m_preeditText;
    QStringList   m_candidates;
    size_t        m_candidateOffset = 0;
};

} // namespace mod::rime

#endif // RIMEWRAPPER_H
