#pragma once
#include "core/session.h"

#include <QHash>
#include <QWidget>

class Console: public QWidget
{
    Q_OBJECT
    Q_PROPERTY(
        aten::Session* session READ session WRITE setSession NOTIFY
            sessionChanged)
public:
    static constexpr auto fullScreenShortcut =
        Qt::CTRL | Qt::ALT | Qt::Key_Return;

    explicit Console(QWidget* parent = nullptr);
    ~Console() override;

    aten::Session* session() const
    {
        return connection;
    }

    void setSession(aten::Session* s);
    void paintEvent(QPaintEvent* event) override;

    QImage snapshot() const
    {
        return frame;
    }

    QSize remoteFrameSize() const
    {
        return frame.size();
    }

    void setView(bool actual, bool smooth);

    void cancelInput()
    {
        release();
    }

    void setDiagnostics(bool enabled)
    {
        diagnostics = enabled;
    }

    void paste(const QString& text, const QString& layout = "us");
    static quint32 characterUsage(QChar c, bool& shift);
    Q_INVOKABLE bool saveScreenshot(const QUrl& file);
signals:
    void diagnostic(const QString& message);
    void sessionChanged();
    void isoDropped(const QString& path);

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    bool event(QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    QPointer<aten::Session> connection;
    QImage frame;
    quint64 receivedFrames = 0, paintedFrame = 0, paintEvents = 0;
    bool diagnostics = false;
    bool actual = false, smooth = false;
    QTimer pasteTimer;
    QString pasteText, pasteLayout;
    qsizetype pasteAt = 0;
    QHash<quint64, quint32> held;
    QList<quint64> pendingModifiers;
    Qt::MouseButtons forwardedButtons;
    void flushModifiers();
    QRectF imageRect() const;
    void pointer(QPointF point, Qt::MouseButtons buttons, int wheel = 0);
    void release();
};
