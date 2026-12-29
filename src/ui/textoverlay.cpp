#include "textoverlay.h"

#include "console.h"
#include "core/ocr.h"

#include <QClipboard>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>

namespace {
class TextOverlay final: public QWidget
{
public:
    TextOverlay(QWidget* view, Console* target, const QString& language)
        : QWidget(view)
        , console(target)
        , frame(target->snapshot())
    {
        setObjectName("textOverlay");
        setAttribute(Qt::WA_DeleteOnClose);
        setAttribute(Qt::WA_NoMousePropagation);
        setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
        view->installEventFilter(this);
        setGeometry(view->rect());
        console->cancelInput();
        console->setEnabled(false);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addStretch();
        auto* bar = new QWidget;
        bar->setAutoFillBackground(true);
        auto* actions = new QHBoxLayout(bar);
        status->setWordWrap(true);
        actions->addWidget(status, 1);
        auto* close = new QPushButton("Resume live view");
        actions->addWidget(copy);
        actions->addWidget(close);
        layout->addWidget(bar);
        copy->setEnabled(false);
        connect(copy, &QPushButton::clicked, this, &TextOverlay::copySelection);
        connect(close, &QPushButton::clicked, this, &QWidget::close);
        connect(
            &watcher,
            &QFutureWatcher<aten::ScreenText>::finished,
            this,
            [this]
            {
                result = watcher.result();
                if (!result.error.isEmpty()) {
                    status->setText(result.error);
                } else if (result.words.isEmpty()) {
                    status->setText("No text detected.");
                } else {
                    status->setText(
                        "Frozen frame · Drag across words to select · Esc to "
                        "resume");
                }
                update();
            });
        watcher.setFuture(aten::recognizeScreenAsync(frame, true, language));
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == parentWidget() && event->type() == QEvent::Resize) {
            setGeometry(parentWidget()->rect());
        }
        return QWidget::eventFilter(watched, event);
    }

    void closeEvent(QCloseEvent* event) override
    {
        console->setEnabled(true);
        console->setFocus();
        QWidget::closeEvent(event);
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), Qt::black);
        if (frame.isNull()) {
            return;
        }
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.setTransform(imageTransform());
        painter.drawImage(QPointF(), frame);
        for (qsizetype i = 0; i < result.words.size(); ++i) {
            const auto box = result.words[i].bounds;
            if (i >= qMin(first, last) && i <= qMax(first, last)) {
                painter.fillRect(box, QColor(50, 150, 255, 140));
            } else {
                painter.setPen(QPen(QColor(100, 190, 255, 160), 0));
                painter.drawLine(box.bottomLeft(), box.bottomRight());
            }
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (!result.words.isEmpty() && event->button() == Qt::LeftButton) {
            setFocus();
            first = wordAt(event->position());
            selectTo(first);
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        const auto word = wordAt(event->position());
        setCursor(word >= 0 ? Qt::IBeamCursor : Qt::ArrowCursor);
        if (event->buttons().testFlag(Qt::LeftButton) && first >= 0 &&
            word >= 0)
        {
            selectTo(word);
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton && first >= 0) {
            const auto word = wordAt(event->position());
            if (word >= 0) {
                selectTo(word);
            }
        }
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (event->matches(QKeySequence::SelectAll) && !result.words.isEmpty())
        {
            first = 0;
            selectTo(result.words.size() - 1);
        } else if (event->matches(QKeySequence::Copy)) {
            copySelection();
        } else if (event->key() == Qt::Key_Escape) {
            close();
        }
    }

private:
    Console* console;
    QImage frame;
    QFutureWatcher<aten::ScreenText> watcher;
    aten::ScreenText result;
    QLabel* status = new QLabel("Reading console snapshot…");
    QPushButton* copy = new QPushButton("Copy selection");
    qsizetype first = -1, last = -1;

    QTransform imageTransform() const
    {
        const auto available = status->parentWidget()->y();
        const auto scale = qMin(
            qreal(width()) / frame.width(),
            qreal(available) / frame.height());
        QTransform transform;
        transform.translate(
            (width() - scale * frame.width()) / 2,
            (available - scale * frame.height()) / 2);
        transform.scale(scale, scale);
        return transform;
    }

    qsizetype wordAt(QPointF point) const
    {
        if (result.words.isEmpty()) {
            return -1;
        }
        const auto pixel = imageTransform().inverted().map(point);
        for (qsizetype i = 0; i < result.words.size(); ++i) {
            if (result.words[i].bounds.contains(pixel)) {
                return i;
            }
        }
        return -1;
    }

    void selectTo(qsizetype word)
    {
        last = word;
        copy->setEnabled(last >= 0);
        status->setText(
            "Frozen frame · Drag across words to select · Esc to resume");
        update();
    }

    void copySelection()
    {
        if (last >= 0) {
            QGuiApplication::clipboard()->setText(
                result.selection(first, last));
            status->setText("Copied · Esc to resume");
        }
    }
};
}   // namespace

void selectScreenText(QWidget* view, Console* console, const QString& language)
{
    if (!console->isEnabled()) {
        return;
    }
    auto* overlay = new TextOverlay(view, console, language);
    overlay->show();
    overlay->setFocus();
}
