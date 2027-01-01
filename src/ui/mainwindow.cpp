#include "mainwindow.h"

#include "clientselector.h"
#include "core/keyboard.h"
#include "core/ocr.h"
#include "textoverlay.h"

#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStatusBar>
#include <QTabBar>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>

MainWindow::MainWindow(aten::Profiles* p, aten::DebugLog* l, bool test)
    : profiles(p)
    , log(l)
    , smoke(test)
{
    setWindowTitle("QATENtion");
    resize(1100, 800);
    setMinimumSize(640, 400);
    tabs = new QTabWidget(this);
    tabs->setTabsClosable(true);
    tabs->setMovable(true);
    setCentralWidget(tabs);
    auto* plus = new QToolButton(tabs);
    plus->setObjectName("newSessionButton");
    plus->setText("+ New tab");
    plus->setAutoRaise(false);
    plus->setAccessibleName("New session tab");
    plus->setToolTip("Open a new tab and choose a profile");
    tabs->setCornerWidget(plus);
    connect(
        plus,
        &QToolButton::clicked,
        this,
        [this]
        {
            addTab();
            connectionDialog();
        });
    connect(
        tabs,
        &QTabWidget::tabBarDoubleClicked,
        this,
        [this](int index)
        {
            if (index < 0) {
                return;
            }
            for (auto* t: sessions) {
                if (t->scroll == tabs->widget(index) && t->options.isEmpty()) {
                    tabs->setCurrentIndex(index);
                    connectionDialog();
                    break;
                }
            }
        });
    connect(tabs, &QTabWidget::tabCloseRequested, this, &MainWindow::closeTab);
    connect(
        tabs,
        &QTabWidget::currentChanged,
        this,
        [this]
        {
            if (auto* t = current()) {
                log->write(
                    QString("[tab %1 | %2] Selected").arg(t->id).arg(t->name));
            }
            for (auto* t: sessions) {
                t->console->cancelInput();
            }
            applyPreferences();
            updateTabs();
        });
    logDock = new QDockWidget("Log", this);
    logDock->setObjectName("logPanel");
    auto* text = new QPlainTextEdit(logDock);
    text->setReadOnly(true);
    text->setMaximumBlockCount(3000);
    logDock->setWidget(text);
    addDockWidget(Qt::BottomDockWidgetArea, logDock);
    logDock->hide();
    // Batch display updates: packet logging must not repaint the whole log on
    // each frame.
    auto* flush = new QTimer(this);
    flush->setInterval(250);
    connect(
        flush,
        &QTimer::timeout,
        this,
        [this, text]
        {
            if (logDock->isVisible() && text->toPlainText() != log->text()) {
                text->setPlainText(log->text());
                text->moveCursor(QTextCursor::End);
            }
        });
    flush->start();
    fps = settings.value("fps", 0).toInt();
    fullSeconds = settings.value("fullSeconds", 5).toInt();
    quality = settings.value("quality", 11).toInt();
    mode = settings.value("imageMode", 0).toInt();
    makeMenus();
    if (!smoke) {
        restoreGeometry(settings.value("geometry").toByteArray());
        restoreState(settings.value("windowState").toByteArray());
    }
    if (!smoke && reopenAction->isChecked()) {
        const auto entries = profiles->entries();
        for (const auto& name: settings.value("openTabs").toStringList()) {
            for (const auto& entry: entries) {
                if (entry.toMap().value("name").toString() == name) {
                    auto* t = addTab(name);
                    t->options = entry.toMap();
                    t->options["autoReconnect"] = reconnectAction->isChecked();
                    // Restore the workspace, but require an explicit Connect
                    // before network activity.
                    break;
                }
            }
        }
        if (tabs->count() > 0) {
            tabs->setCurrentIndex(qBound(
                0,
                settings.value("activeTab", 0).toInt(),
                tabs->count() - 1));
        }
    }
    if (tabs->count() == 0) {
        addTab();
    }
    applyPreferences();
    updateTabs();
}

MainWindow::~MainWindow()
{
    closing = true;
    tabs->disconnect(this);
    for (auto* t: sessions) {
        t->session->disconnect(this);
        t->media->disconnect(this);
        t->console->disconnect(this);
        t->media->unmount();
        t->session->close();
        delete t->scroll;
        delete t;
    }
    sessions.clear();
}

QString MainWindow::Tab::mediaStatus() const
{
    return session->sharedIsoControls() ? session->sharedIsoStatus()
                                        : media->status();
}

MainWindow::Tab* MainWindow::current() const
{
    for (auto* t: sessions) {
        if (t->scroll == tabs->currentWidget()) {
            return t;
        }
    }
    return nullptr;
}

MainWindow::Tab* MainWindow::addTab(const QString& name)
{
    auto* scroll = new QScrollArea(tabs);
    auto* console = new Console(scroll);
    scroll->setWidget(console);
    scroll->setWidgetResizable(true);
    auto* t = new Tab{
        console,
        scroll,
        new aten::Session(console),
        new aten::Media(console),
        {},
        name,
        nextTabId++};
    console->setSession(t->session);
    sessions.append(t);
    console->setDiagnostics(log->enabled());
    connect(
        log,
        &aten::DebugLog::enabledChanged,
        console,
        [this, console] { console->setDiagnostics(log->enabled()); });
    connect(
        t->session,
        &aten::Session::stateChanged,
        this,
        [this, t]
        {
            t->console->update();
            applyPreferences();
            updateTabs();
        });
    auto diagnostic = [this, t](const QString& s)
    {
        log->write(QString("[tab %1 | %2] %3").arg(t->id).arg(t->name, s));
    };
    connect(t->session, &aten::Session::diagnostic, this, diagnostic);
    connect(
        t->session,
        &aten::Session::consoleCertificateUntrusted,
        this,
        [this,
         t](const QString& host, quint16 port, const QSslCertificate& cert)
        {
            const auto snapshot = t->options;
            const auto fingerprint = QString::fromLatin1(
                cert.digest(QCryptographicHash::Sha256).toHex());
            auto* box = new QMessageBox(
                QMessageBox::Warning,
                "Trust console certificate?",
                QString(
                    "The console at %1:%2 could not be verified. Compare "
                    "this SHA-256 fingerprint with a trusted source before "
                    "saving it for this profile.\n\n%3\n\nHTTPS "
                    "verification remains enabled. Future console "
                    "certificate changes will be blocked.")
                    .arg(host)
                    .arg(port)
                    .arg(fingerprint),
                QMessageBox::Cancel,
                t->console);
            box->setObjectName("consoleCertificateTrustDialog");
            box->setTextFormat(Qt::PlainText);
            box->setDetailedText(
                "Subject: " +
                cert.subjectInfo(QSslCertificate::CommonName).join(", ") +
                "\nIssuer: " +
                cert.issuerInfo(QSslCertificate::CommonName).join(", ") +
                "\nExpires: " + cert.expiryDate().toString(Qt::ISODate));
            auto* trust =
                box->addButton("Trust and save", QMessageBox::AcceptRole);
            box->setDefaultButton(QMessageBox::Cancel);
            box->setAttribute(Qt::WA_DeleteOnClose);
            QPointer<aten::Session> session = t->session;
            connect(
                box,
                &QMessageBox::finished,
                this,
                [this,
                 t,
                 session,
                 box,
                 trust,
                 snapshot,
                 host,
                 port,
                 fingerprint]
                {
                    if (box->clickedButton() != trust || !session ||
                        !sessions.contains(t) || t->session != session ||
                        t->options != snapshot || session->busy())
                    {
                        return;
                    }
                    QVariantMap saved;
                    for (const auto& v: profiles->entries()) {
                        if (v.toMap().value("name") == snapshot.value("name")) {
                            saved = v.toMap();
                        }
                    }
                    if (saved.isEmpty() ||
                        saved.value("host") != snapshot.value("host") ||
                        saved.value("consoleTrust") !=
                            snapshot.value("consoleTrust"))
                    {
                        QMessageBox::warning(
                            this,
                            "Profile changed",
                            "The profile changed while this dialog was open. "
                            "Connect again to review its certificate.");
                        return;
                    }
                    const QVariantMap pin{
                        {"host", host},
                        {"port", port},
                        {"sha256", fingerprint}};
                    saved["consoleTrust"] = pin;
                    if (!profiles->save(
                            saved.value("name").toString(),
                            saved)) {
                        QMessageBox::warning(
                            this,
                            "Cannot save certificate",
                            profiles->error());
                        return;
                    }
                    t->options["consoleTrust"] = pin;
                    session->open(t->options);
                });
            box->open();
        });
    connect(console, &Console::diagnostic, this, diagnostic);
    if (!traceFolder.isEmpty() &&
        !t->session->startVideoTrace(
            traceFolder + QString("/tab-%1.jsonl").arg(t->id)))
    {
        diagnostic("Cannot start video trace");
    }
    connect(
        t->session,
        &aten::Session::unsupportedFrame,
        log,
        &aten::DebugLog::capture);
    connect(t->media, &aten::Media::diagnostic, this, diagnostic);
    connect(
        t->session,
        &aten::Session::powerResult,
        this,
        [this, t](const QString& message)
        {
            if (current() == t) {
                statusBar()->showMessage(message, 5000);
            }
        });
    connect(
        t->media,
        &aten::Media::changed,
        t->session,
        [session = t->session, media = t->media]
        { session->setKeepMedia(media->hasImage()); });
    connect(t->media, &aten::Media::changed, this, &MainWindow::updateTabs);
    connect(console, &Console::isoDropped, this, &MainWindow::mountIso);
    tabs->setCurrentIndex(
        tabs->addTab(scroll, name.isEmpty() ? "New session" : name));
    t->session->setDisplay(quality, mode);
    applyPreferences();
    return t;
}

void MainWindow::closeTab(int index)
{
    Tab* t = nullptr;
    for (auto* candidate: sessions) {
        if (candidate->scroll == tabs->widget(index)) {
            t = candidate;
        }
    }
    if (!t) {
        return;
    }
    if (t->media->hasImage() &&
        QMessageBox::question(
            this,
            "Close session",
            "Unmount the ISO and close this session?") != QMessageBox::Yes)
    {
        return;
    }
    t->media->unmount();
    t->session->close();
    sessions.removeOne(t);
    tabs->removeTab(index);
    t->session->disconnect(this);
    t->media->disconnect(this);
    t->console->disconnect(this);
    if (t->session->logoutPending()) {
        connect(
            t->session,
            &aten::Session::logoutsFinished,
            t->scroll,
            &QObject::deleteLater);
        QTimer::singleShot(4500, t->scroll, &QObject::deleteLater);
    } else {
        QTimer::singleShot(1100, t->scroll, &QObject::deleteLater);
    }
    delete t;
    if (tabs->count() == 0 && !closing) {
        addTab();
    }
    updateTabs();
}

void MainWindow::updateTabs()
{
    if (closing) {
        return;
    }
    auto* active = current();
    for (auto* t: sessions) {
        const int i = tabs->indexOf(t->scroll);
        if (i < 0) {
            continue;
        }
        tabs->setTabText(
            i,
            QString("%1 [%2]")
                .arg(t->name.isEmpty() ? "New session" : t->name)
                .arg(t->id));
        tabs->setTabToolTip(
            i,
            t->options.isEmpty()
                ? "Double-click to choose a profile"
                : t->session->status() + "\n" + t->mediaStatus());
        QPixmap icon(12, 12);
        icon.fill(Qt::transparent);
        QPainter painter(&icon);
        painter.setPen(Qt::NoPen);
        painter.setBrush(
            t->session->connected()
                ? (t->session->hostPower() == 0 ? QColor(Qt::gray)
                                                : QColor(40, 160, 70))
                : QColor(Qt::gray));
        painter.drawEllipse(2, 2, 8, 8);
        tabs->setTabIcon(i, QIcon(icon));
    }
    const bool online = active && active->session->connected();
    for (auto* action: onlineActions) {
        action->setEnabled(online);
    }
    const bool aten = active && active->session->atenControls();
    for (auto* action: displayActions) {
        action->setEnabled(
            !active || active->session->displayPreferencesAvailable());
    }
    for (auto* action: atenActions) {
        action->setEnabled(aten);
    }
    for (auto* action: powerActions) {
        action->setEnabled(active && active->session->powerControls());
    }
    const bool shared = active && active->session->sharedIsoControls();
    mountAction->setText(shared ? "Mount BMC share" : "Mount ISO…");
    unmountAction->setText(shared ? "Eject BMC share" : "Unmount ISO");
    mountAction->setEnabled(
        shared ? !active->session->sharedIsoBusy()
               : active && active->session->mediaControls() &&
                     !active->media->hasImage());
    unmountAction->setEnabled(
        shared ? !active->session->sharedIsoBusy()
               : active && active->media->hasImage());
    if (auto* status = findChild<QAction*>("mediaStatus")) {
        status->setText(active ? active->mediaStatus() : "No session");
    }
    if (active) {
        statusBar()->showMessage(
            active->session->status() + "  |  " + active->mediaStatus());
        setWindowTitle(
            (active->name.isEmpty() ? QString() : active->name + " — ") +
            "QATENtion");
    }
}

void MainWindow::applyPreferences()
{
    if (!actualAction) {
        return;
    }
    for (auto* t: sessions) {
        const auto endpoint = t->session->mediaEndpoint();
        bool duplicate = false;
        if (t->session->connected()) {
            for (auto* other: sessions) {
                const auto candidate = other->session->mediaEndpoint();
                if (other != t && other->session->connected() &&
                    endpoint.port == candidate.port &&
                    endpoint.host.compare(
                        candidate.host,
                        Qt::CaseInsensitive) == 0)
                {
                    duplicate = true;
                    break;
                }
            }
        }
        t->session->setDuplicateEndpoint(duplicate && traceFolder.isEmpty());
        t->console->setView(
            actualAction->isChecked(),
            smoothAction->isChecked());
        t->session->setStreaming(
            t == current() || backgroundAction->isChecked(),
            fps > 0 ? 1000 / fps : 0,
            fullSeconds);
    }
}

void MainWindow::makeMenus()
{
    auto action = [this](
                      QMenu* menu,
                      const QString& name,
                      const std::function<void()>& callback,
                      bool online = false)
    {
        auto* a = menu->addAction(name);
        connect(a, &QAction::triggered, this, callback);
        if (online) {
            onlineActions.append(a);
        }
        return a;
    };
    auto toggle = [this](
                      QMenu* menu,
                      const QString& name,
                      const QString& key,
                      bool initial)
    {
        auto* a = menu->addAction(name);
        a->setCheckable(true);
        a->setChecked(settings.value(key, initial).toBool());
        connect(
            a,
            &QAction::toggled,
            this,
            [this, key](bool checked)
            {
                if (!smoke) {
                    settings.setValue(key, checked);
                }
                applyPreferences();
            });
        return a;
    };
    auto* power = menuBar()->addMenu("&Power");
    const QStringList powerNames = {
        "Power off",
        "Power on",
        "Reset",
        "Soft off (ACPI)"};
    for (int code: {1, 0, 2, 3}) {
        powerActions.append(action(
            power,
            powerNames[code],
            [this, code, powerNames]
            {
                auto* t = current();
                if (!t) {
                    return;
                }
                if (QMessageBox::question(
                        this,
                        powerNames[code],
                        powerNames[code] + " " + t->name + "?") ==
                    QMessageBox::Yes)
                {
                    t->session->power(code);
                }
            }));
    }
    auto* keys = menuBar()->addMenu("&Keys");
    action(
        keys,
        "Ctrl+Alt+Del",
        [this]
        {
            if (current()) {
                current()->session->ctrlAltDelete();
            }
        },
        true);
    auto choices = [this, keys](
                       const QString& title,
                       const QString& setting,
                       const QStringList& codes,
                       QString& selected)
    {
        auto* menu = keys->addMenu(title);
        // QObject parent ownership: the menu deletes this group.
        auto* group = new QActionGroup(menu);
        const auto saved = settings.value(setting).toString();
        if (!smoke && codes.contains(saved)) {
            selected = saved;
        }
        for (const auto& code: codes) {
            const auto name =
                setting == "pasteLayout"
                    ? QLocale::territoryToString(
                          QLocale::codeToTerritory(code.toUpper()))
                    : QLocale::languageToString(QLocale::codeToLanguage(code));
            auto* action = menu->addAction(name + " (" + code + ")");
            group->addAction(action);
            action->setCheckable(true);
            action->setChecked(code == selected);
            connect(
                action,
                &QAction::triggered,
                this,
                [this, setting, code, &selected]
                {
                    selected = code;
                    if (!smoke) {
                        settings.setValue(setting, code);
                    }
                });
        }
    };   // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks)
    choices(
        "Paste keyboard layout",
        "pasteLayout",
        aten::keyboardLayouts(),
        pasteLayout);
    choices("OCR language", "ocrLanguage", aten::ocrLanguages(), ocrLanguage);
    action(keys, "Paste clipboard to host…", [this] { paste(); }, true);
    auto* send = keys->addMenu("Send keys");
    const QList<QPair<QString, QList<quint32>>> combos = {
        {"Alt+Tab", {0xe2, 0x2b}},
        {"Alt+F4", {0xe2, 0x3d}},
        {"Alt+Space", {0xe2, 0x2c}},
        {"Ctrl+Esc", {0xe0, 0x29}},
        {"Windows key", {0xe3}},
        {"Print Screen", {0x46}}};
    for (const auto& c: combos) {
        action(
            send,
            c.first,
            [this, c]
            {
                if (current()) {
                    current()->session->combo(c.second);
                }
            },
            true);
    }
    action(
        send,
        "Custom combination…",
        [this]
        {
            bool ok = false;
            const auto input = QInputDialog::getText(
                this,
                "Send key combination",
                "USB HID usages in hexadecimal, separated by spaces\nExample: "
                "e0 e2 4c = Ctrl+Alt+Del",
                QLineEdit::Normal,
                {},
                &ok);
            if (!ok || !current()) {
                return;
            }
            QList<quint32> codes;
            for (const auto& part: input.split(' ', Qt::SkipEmptyParts)) {
                bool valid = false;
                auto code = part.toUInt(&valid, 16);
                if (!valid || code == 0 || code > 0xe7 || codes.size() >= 16) {
                    QMessageBox::warning(
                        this,
                        "Invalid combination",
                        "Enter up to 16 valid USB HID usages.");
                    return;
                }
                codes.append(code);
            }
            current()->session->combo(codes);
        },
        true);
    keys->addSeparator();
    action(
        keys,
        "Select text on screen",
        [this]
        {
            if (auto* tab = current()) {
                selectScreenText(tab->scroll, tab->console, ocrLanguage);
            }
        },
        true);
    action(keys, "Copy screen text…", [this] { copyScreenText(); }, true);
    action(keys, "Screenshot…", [this] { screenshot(); }, true);
    atenActions.append(action(
        keys,
        "Keyboard / Mouse HotPlug",
        [this]
        {
            if (current()) {
                current()->session->hotplug();
            }
        }));
    auto* mouse = menuBar()->addMenu("&Mouse");
    auto* absolute = mouse->addAction("Absolute");
    absolute->setCheckable(true);
    absolute->setChecked(true);
    for (const auto& name: {"Relative", "Single"}) {
        auto* a = mouse->addAction(name);
        a->setEnabled(false);
        a->setToolTip("Not implemented in ATENtion");
    }
    auto* view = menuBar()->addMenu("&View");
    action(
        view,
        "Refresh",
        [this]
        {
            if (current()) {
                current()->session->refresh();
            }
        },
        true);
    auto* fullscreen = action(
        view,
        "Full screen",
        [this] { isFullScreen() ? showNormal() : showFullScreen(); });
    fullscreen->setShortcut(Console::fullScreenShortcut);
    fullscreen->setAutoRepeat(false);
    actualAction = toggle(view, "Actual size (1:1)", "actualSize", false);
    action(
        view,
        "Size window to host",
        [this]
        {
            if (current() && !current()->console->remoteFrameSize().isEmpty()) {
                resize(
                    current()->console->remoteFrameSize() +
                    QSize(
                        24,
                        menuBar()->height() + statusBar()->height() +
                            tabs->tabBar()->height() + 24));
            }
        });
    smoothAction = toggle(view, "Smooth scaling", "smoothScaling", false);
    auto radio = [this](
                     QMenu* menu,
                     const QList<QPair<QString, int>>& items,
                     int currentValue,
                     const std::function<void(int)>& apply)
    {
        // QObject parent ownership: the menu deletes this group.
        auto* group = new QActionGroup(menu);
        for (const auto& item: items) {
            auto* a = menu->addAction(item.first);
            a->setCheckable(true);
            a->setChecked(item.second == currentValue);
            group->addAction(a);
            connect(
                a,
                &QAction::triggered,
                this,
                [apply, item] { apply(item.second); });
        }
    };   // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks)
    const auto displayMenu = [this, view](const QString& title)
    {
        auto* menu = view->addMenu(title);
        displayActions.append(menu->menuAction());
        return menu;
    };
    radio(
        displayMenu("Full-frame requests"),
        {{"Continuous", -1},
         {"Every second", 1},
         {"Every 2 seconds", 2},
         {"Every 3 seconds", 3},
         {"Every 5 seconds", 5},
         {"Every 10 seconds", 10},
         {"Off (incremental only)", 0}},
        fullSeconds,
        [this](int value)
        {
            fullSeconds = value;
            applyPreferences();
        });
    backgroundAction = toggle(
        view,
        "Keep background tabs streaming",
        "backgroundStreaming",
        false);
    radio(
        displayMenu("Frame rate limit"),
        {{"Unlimited", 0}, {"60 FPS", 60}, {"30 FPS", 30}, {"10 FPS", 10}},
        fps,
        [this](int value)
        {
            fps = value;
            applyPreferences();
        });
    auto* display = displayMenu("Display preference");
    auto* qualityMenu = new QMenu("Quality", display);
    // The BMC takes quality and format together, so quality needs a format.
    qualityMenu->setEnabled(mode != 0);
    radio(
        display,
        {{"Server default", 0},
         {"Enhanced text (4:4:4)", 444},
         {"Normal (4:2:2)", 422}},
        mode,
        [this, qualityMenu](int value)
        {
            mode = value;
            qualityMenu->setEnabled(mode != 0);
            for (auto* t: sessions) {
                t->session->setDisplay(quality, mode);
            }
        });
    display->addMenu(qualityMenu);
    radio(
        qualityMenu,
        {{"11 (best)", 11}, {"9", 9}, {"6", 6}, {"3", 3}, {"0 (lowest)", 0}},
        quality,
        [this](int value)
        {
            quality = value;
            for (auto* t: sessions) {
                t->session->setDisplay(quality, mode);
            }
        });
    auto* connection = menuBar()->addMenu("&Connection");
    action(
        connection,
        "New session tab…",
        [this]
        {
            addTab();
            connectionDialog();
        });
    action(
        connection,
        "Connect / Change server…",
        [this] { connectionDialog(); });
    action(
        connection,
        "Reconnect current",
        [this]
        {
            if (auto* t = current()) {
                if (t->options.value("clientMode") == "custom" &&
                    !t->options.contains("clientIdentity"))
                {
                    connectionDialog();
                    return;
                }
                t->console->cancelInput();
                t->options["autoReconnect"] = reconnectAction->isChecked();
                t->session->open(t->options);
            }
        });
    action(
        connection,
        "Disconnect",
        [this]
        {
            if (auto* t = current()) {
                t->media->unmount();
                t->session->close();
            }
        });
    reconnectAction =
        toggle(connection, "Auto reconnect", "autoReconnect", true);
    connect(
        reconnectAction,
        &QAction::toggled,
        this,
        [this](bool enabled)
        {
            for (auto* t: sessions) {
                t->options["autoReconnect"] = enabled;
                t->session->setAutoReconnect(enabled, t->options);
            }
        });
    reopenAction =
        toggle(connection, "Reopen tabs on startup", "reopenTabs", true);
    connection->addSeparator();
    action(
        connection,
        "User list…",
        [this]
        {
            if (current()) {
                QMessageBox::information(
                    this,
                    "Console users",
                    current()->session->users().isEmpty()
                        ? "No session list received from BMC."
                        : current()->session->users().join('\n'));
            }
        },
        true);
    action(
        connection,
        "Session information…",
        [this]
        {
            if (!current()) {
                return;
            }
            auto* dialog = new QDialog(this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setWindowTitle("Session information");
            auto* layout = new QVBoxLayout(dialog);
            auto* label = new QLabel(dialog);
            label->setTextInteractionFlags(Qt::TextSelectableByMouse);
            layout->addWidget(label);
            auto* timer = new QTimer(dialog);
            QPointer<aten::Session> session = current()->session;
            auto update = [label, session]
            {
                label->setText(
                    session ? session->information() : "Session closed");
            };
            update();
            connect(timer, &QTimer::timeout, dialog, update);
            timer->start(1000);
            dialog->show();
        });
    auto* logging = menuBar()->addMenu("&Logging");
    action(
        logging,
        "Record video trace for 60 seconds…",
        [this]
        {
            if (!traceFolder.isEmpty()) {
                return;
            }
            const auto parent = QFileDialog::getExistingDirectory(
                this,
                "Save video traces (contain screen content)");
            if (parent.isEmpty()) {
                return;
            }
            const auto folder =
                parent + "/qatention-trace-" +
                QUuid::createUuid().toString(QUuid::WithoutBraces);
            if (!QDir().mkpath(folder)) {
                QMessageBox::warning(
                    this,
                    "Trace",
                    "Cannot create trace folder");
                return;
            }
            traceFolder = folder;
            log->setEnabled(true);
            for (auto* t: sessions) {
                if (!t->session->startVideoTrace(
                        folder + QString("/tab-%1.jsonl").arg(t->id)))
                {
                    log->write(
                        QString("Cannot start trace for tab %1").arg(t->id));
                }
            }
            log->write(
                "Video trace active for 60 seconds; duplicate-endpoint "
                "workaround temporarily disabled. Reconnect both tabs before "
                "reproducing.");
            applyPreferences();
            QTimer::singleShot(
                60000,
                this,
                [this, folder]
                {
                    for (auto* t: sessions) {
                        t->session->stopVideoTrace();
                    }
                    traceFolder.clear();
                    applyPreferences();
                    QFile summary(folder + "/diagnostic.log");
                    if (summary.open(QIODevice::WriteOnly)) {
                        summary.setPermissions(
                            QFileDevice::ReadOwner | QFileDevice::WriteOwner);
                        summary.write(log->text().toUtf8());
                    }
                    log->write("Video trace saved: " + folder);
                });
        });
    auto* enabled = logging->addAction("Enable debug logging");
    enabled->setCheckable(true);
    enabled->setChecked(log->enabled());
    connect(enabled, &QAction::toggled, log, &aten::DebugLog::setEnabled);
    connect(
        log,
        &aten::DebugLog::enabledChanged,
        enabled,
        [this, enabled] { enabled->setChecked(log->enabled()); });
    logging->addAction(logDock->toggleViewAction());
    action(
        logging,
        "Open log file",
        [this]
        { QDesktopServices::openUrl(QUrl::fromLocalFile(log->path())); });
    action(logging, "Clear log", [this] { log->clear(); });
    auto* storage = menuBar()->addMenu("&Storage");
    auto* status = storage->addAction("No media mounted");
    status->setObjectName("mediaStatus");
    status->setEnabled(false);
    connect(
        storage,
        &QMenu::aboutToShow,
        this,
        [this, status]
        {
            status->setText(
                current() ? current()->mediaStatus() : "No session");
            if (auto* t = current();
                t && t->session->connected() && !t->media->busy())
            {
                t->session->probeMedia(*t->media);
            }
        });
    connect(
        storage,
        &QMenu::aboutToHide,
        this,
        [this, status]
        {
            if (current()) {
                status->setText(current()->mediaStatus());
            }
        });
    storage->addSeparator();
    mountAction = action(
        storage,
        "Mount ISO…",
        [this]
        {
            if (auto* t = current(); t && t->session->sharedIsoControls()) {
                t->session->setSharedIsoMounted(true);
                return;
            }
            const auto path = QFileDialog::getOpenFileName(
                this,
                "Mount ISO",
                settings.value("isoDirectory").toString(),
                "ISO images (*.iso);;All files (*)");
            if (!path.isEmpty()) {
                mountIso(path);
            }
        });
    unmountAction = action(
        storage,
        "Unmount ISO",
        [this]
        {
            if (auto* t = current()) {
                if (t->session->sharedIsoControls()) {
                    t->session->setSharedIsoMounted(false);
                } else {
                    t->media->unmount();
                }
            }
        });
    auto* help = menuBar()->addMenu("&Help");
    action(
        help,
        "About QATENtion",
        [this]
        {
            QMessageBox::about(
                this,
                "QATENtion",
                "QATENtion " + QCoreApplication::applicationVersion() +
                    " — Qt/C++ ATEN console viewer\nBased on "
                    "ATENtion.\n\nNative desktop menus, console sessions and "
                    "read-only ISO "
                    "redirection.\nhttps://github.com/librarian/qatention");
        });
    action(help, "About Qt", [this] { QMessageBox::aboutQt(this); });
}

void MainWindow::applyLaunch(
    const QVariantMap& options,
    const QString& profileName,
    bool connectNow)
{
    QString label = options.value("name").toString().trimmed();
    if (label.isEmpty()) {
        label = profileName.trimmed();
    }
    if (label.isEmpty()) {
        label = options.value("host").toString().trimmed();
    }
    Tab* t = nullptr;
    if (!profileName.isEmpty()) {
        for (auto* candidate: sessions) {
            if (candidate->name == profileName && !candidate->session->busy()) {
                t = candidate;
                tabs->setCurrentWidget(t->scroll);
                break;
            }
        }
    }
    if (!t) {
        if (auto* active = current();
            active && tabs->count() == 1 && active->options.isEmpty())
        {
            t = active;
        } else {
            t = addTab(label);
        }
    }
    t->options = options;
    t->options["autoReconnect"] = reconnectAction->isChecked();
    t->name = std::move(label);
    updateTabs();
    if (!connectNow) {
        openConnectionDialog();
        return;
    }
    if (t->options.value("host").toString().trimmed().isEmpty() ||
        t->options.value("user").toString().isEmpty() ||
        t->options.value("password").toString().isEmpty())
    {
        const QString message =
            "Missing credentials: enter a host, username and password (or "
            "tokens).";
        statusBar()->showMessage(message, 10000);
        openConnectionDialog(message);
        return;
    }
    t->console->cancelInput();
    t->session->setDisplay(quality, mode);
    t->session->open(t->options);
    applyPreferences();
    t->console->setFocus();
}

void MainWindow::connectionDialog()
{
    openConnectionDialog();
}

void MainWindow::openConnectionDialog(const QString& notice)
{
    auto* t = current();
    if (!t) {
        t = addTab();
    }
    QDialog dialog(this);
    dialog.setObjectName("connectionDialog");
    dialog.setWindowTitle("Connect to a BMC");
    dialog.resize(580, 600);
    auto* outer = new QVBoxLayout(&dialog);
    if (!notice.isEmpty()) {
        auto* noticeLabel = new QLabel(notice, &dialog);
        noticeLabel->setObjectName("connectionNotice");
        noticeLabel->setWordWrap(true);
        outer->addWidget(noticeLabel);
    }
    auto* scroll = new QScrollArea(&dialog);
    scroll->setWidgetResizable(true);
    outer->addWidget(scroll);
    auto* fields = new QWidget(scroll);
    scroll->setWidget(fields);
    auto* form = new QFormLayout(fields);
    auto* picker = new QComboBox(fields);
    auto* name = new QLineEdit(fields);
    auto* host = new QLineEdit(fields);
    auto* user = new QLineEdit(fields);
    auto* password = new QLineEdit(fields);
    password->setEchoMode(QLineEdit::Password);
    auto* arm = new QCheckBox("Log in through the BMC web interface", fields);
    auto* tls = new QCheckBox("Use TLS for console and media", fields);
    auto* untrusted = new QCheckBox(
        "Allow unverified BMC certificates (ATENtion compatibility)",
        fields);
    auto* java = new QCheckBox("Switch BMC console interface to Java", fields);
    auto* webPort = new QSpinBox(fields);
    auto* port = new QSpinBox(fields);
    for (auto* spin: {webPort, port}) {
        spin->setRange(1, 65535);
    }
    auto* profileRow = new QWidget(fields);
    auto* row = new QHBoxLayout(profileRow);
    row->setContentsMargins(0, 0, 0, 0);
    row->addWidget(picker, 1);
    auto* newProfile = new QPushButton("New", fields);
    auto* remove = new QPushButton("Delete", fields);
    row->addWidget(newProfile);
    row->addWidget(remove);
    form->addRow("Saved profile", profileRow);
    form->addRow("Name", name);
    form->addRow("Host", host);
    form->addRow(arm);
    form->addRow("Username / token", user);
    form->addRow("Password / token", password);
    form->addRow("HTTPS port", webPort);
    form->addRow("Console port", port);
    form->addRow(tls);
    auto* identity = new ClientSelector(fields);
    form->addRow("Client certificate", identity);
    form->addRow(untrusted);
    form->addRow(java);
    auto* note = new QLabel(
        "Connect saves this profile, including credentials, on this computer. "
        "ATEN BMCs may use separate self-signed certificates for the console "
        "and media.",
        fields);
    note->setWordWrap(true);
    form->addRow(note);
    QVariantMap savedTrust;
    auto* forgetTrust =
        new QPushButton("Forget trusted console certificate", fields);
    form->addRow(forgetTrust);
    forgetTrust->setObjectName("forgetConsoleCertificate");
    connect(
        forgetTrust,
        &QPushButton::clicked,
        &dialog,
        [&]
        {
            savedTrust.clear();
            forgetTrust->setEnabled(false);
        });
    auto reload = [&]
    {
        picker->clear();
        picker->addItem("New profile");
        for (const auto& v: profiles->entries()) {
            picker->addItem(v.toMap().value("name").toString(), v);
        }
    };
    reload();
    auto load = [&](const QVariantMap& o)
    {
        identity->load(o);
        savedTrust = o.value("consoleTrust").toMap();
        forgetTrust->setEnabled(!savedTrust.isEmpty());
        forgetTrust->setToolTip(savedTrust.value("sha256").toString());
        name->setText(o.value("name").toString());
        host->setText(o.value("host").toString());
        user->setText(o.value("user", "ADMIN").toString());
        password->setText(o.value("password").toString());
        arm->setChecked(o.value("autoArm", true).toBool());
        tls->setChecked(o.value("tls", true).toBool());
        untrusted->setChecked(o.value("allowUntrusted", true).toBool());
        java->setChecked(o.value("switchJava", false).toBool());
        port->setValue(o.value("port", 5900).toInt());
        webPort->setValue(o.value("webPort", 443).toInt());
        const int match = o.value("name").toString().isEmpty()
                              ? -1
                              : picker->findText(o.value("name").toString());
        picker->setCurrentIndex(match > 0 ? match : 0);
    };
    connect(
        picker,
        &QComboBox::activated,
        &dialog,
        [&](int) { load(picker->currentData().toMap()); });
    connect(
        newProfile,
        &QPushButton::clicked,
        &dialog,
        [&]
        {
            picker->setCurrentIndex(0);
            load({});
        });
    connect(
        remove,
        &QPushButton::clicked,
        &dialog,
        [&]
        {
            if (picker->currentIndex() > 0 &&
                QMessageBox::question(
                    &dialog,
                    "Delete profile",
                    "Delete " + picker->currentText() + "?") ==
                    QMessageBox::Yes)
            {
                profiles->remove(picker->currentText());
                reload();
                load({});
            }
        });
    connect(
        arm,
        &QCheckBox::toggled,
        &dialog,
        [&](bool on)
        {
            webPort->setEnabled(on);
            java->setEnabled(on);
            port->setEnabled(!on);
            tls->setEnabled(!on);
        });
    load(t->options);
    webPort->setEnabled(arm->isChecked());
    java->setEnabled(arm->isChecked());
    port->setEnabled(!arm->isChecked());
    tls->setEnabled(!arm->isChecked());
    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText("Connect");
    outer->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(
        buttons,
        &QDialogButtonBox::accepted,
        &dialog,
        [&]
        {
            if (host->text().trimmed().isEmpty() || user->text().isEmpty() ||
                password->text().isEmpty())
            {
                QMessageBox::warning(
                    &dialog,
                    "Missing credentials",
                    "Enter a host, username and password (or tokens).");
                return;
            }
            if (t->media->hasImage() &&
                QMessageBox::question(
                    &dialog,
                    "Change connection",
                    "Unmount the ISO and change this connection?") !=
                    QMessageBox::Yes)
            {
                return;
            }
            const QString label = name->text().trimmed().isEmpty()
                                      ? host->text().trimmed()
                                      : name->text().trimmed();
            QVariantMap o = {
                {"host", host->text().trimmed()},
                {"user", user->text()},
                {"password", password->text()},
                {"autoArm", arm->isChecked()},
                {"tls", tls->isChecked()},
                {"allowUntrusted", untrusted->isChecked()},
                {"switchJava", java->isChecked()},
                {"port", port->value()},
                {"webPort", webPort->value()},
                {"autoReconnect", reconnectAction->isChecked()},
                {"name", label}};
            try {
                o.insert(identity->selection());
            } catch (const std::exception& e) {
                QMessageBox::warning(
                    &dialog,
                    "Client certificate",
                    QString::fromUtf8(e.what()));
                return;
            }
            if (!savedTrust.isEmpty()) {
                o["consoleTrust"] = savedTrust;
            }
            if (!profiles->save(label, o)) {
                QMessageBox::warning(
                    &dialog,
                    "Cannot save profile",
                    profiles->error());
                return;
            }
            t->media->unmount();
            t->options = o;
            t->name = label;
            t->session->setDisplay(quality, mode);
            t->session->open(o);
            applyPreferences();
            dialog.accept();
        });
    if (smoke) {
        QTimer::singleShot(
            250,
            &dialog,
            [&dialog]
            {
                const auto path =
                    qEnvironmentVariable("QATENTION_SMOKE_SCREENSHOT");
                if (!path.isEmpty()) {
                    dialog.grab().save(path);
                }
                dialog.reject();
            });
    }
    dialog.exec();
    if (t == current()) {
        t->console->setFocus();
    }
}

void MainWindow::paste()
{
    auto* t = current();
    if (!t) {
        return;
    }
    const auto text = QApplication::clipboard()->text();
    if (text.isEmpty()) {
        return;
    }
    int skipped = 0;
    for (auto c: text) {
        if (c != '\r' && aten::characterKeys(c, pasteLayout).isEmpty()) {
            ++skipped;
        }
    }
    if ((skipped || text.size() > 200) &&
        QMessageBox::question(
            this,
            "Paste to host",
            QString(
                "Type clipboard text using the host's %2 keyboard "
                "layout?\n%1 unsupported characters will be skipped.")
                .arg(skipped)
                .arg(pasteLayout)) != QMessageBox::Yes)
    {
        return;
    }
    t->console->setFocus();
    t->console->paste(text, pasteLayout);
}

void MainWindow::copyScreenText()
{
    if (!current()) {
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle("Copy screen text — " + current()->name);
    dialog.resize(720, 440);
    auto* layout = new QVBoxLayout(&dialog);
    auto* status = new QLabel("Reading console snapshot…");
    auto* preview = new QPlainTextEdit;
    preview->setReadOnly(true);
    preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    preview->setLineWrapMode(QPlainTextEdit::NoWrap);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto* copy = buttons->addButton("Copy all", QDialogButtonBox::ActionRole);
    copy->setEnabled(false);
    layout->addWidget(status);
    layout->addWidget(preview);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(
        copy,
        &QPushButton::clicked,
        &dialog,
        [&]
        {
            QApplication::clipboard()->setText(preview->toPlainText());
            dialog.accept();
        });
    QFutureWatcher<aten::ScreenText> watcher;
    connect(
        &watcher,
        &QFutureWatcher<aten::ScreenText>::finished,
        &dialog,
        [&]
        {
            const auto result = watcher.result();
            if (!result.error.isEmpty()) {
                status->setText(result.error);
            } else if (result.text.isEmpty()) {
                status->setText("No text detected.");
            } else {
                status->setText(
                    "Select text to copy or copy all. Check for recognition "
                    "errors.");
                preview->setPlainText(result.text);
                copy->setEnabled(true);
            }
        });
    watcher.setFuture(
        aten::recognizeScreenAsync(
            current()->console->snapshot(),
            false,
            ocrLanguage));
    dialog.exec();
}

void MainWindow::screenshot()
{
    if (!current()) {
        return;
    }
    const auto file = QFileDialog::getSaveFileName(
        this,
        "Save screenshot",
        "console.png",
        "PNG image (*.png)");
    if (!file.isEmpty() &&
        !current()->console->saveScreenshot(QUrl::fromLocalFile(file)))
    {
        QMessageBox::warning(
            this,
            "Screenshot",
            "Could not save the screenshot.");
    }
}

void MainWindow::mountIso(const QString& path)
{
    auto* t = current();
    if (!t || !t->session->mediaControls()) {
        return;
    }
    if (!smoke) {
        settings.setValue("isoDirectory", QFileInfo(path).absolutePath());
    }
    t->session->mountMedia(*t->media, path);
}

void MainWindow::saveSettings()
{
    if (smoke) {
        return;
    }
    QStringList names;
    int activeIndex = 0;
    for (int i = 0; i < tabs->count(); ++i) {
        for (auto* t: sessions) {
            if (t->scroll == tabs->widget(i) && !t->name.isEmpty()) {
                if (i == tabs->currentIndex()) {
                    activeIndex = int(names.size());
                }
                names.append(t->name);
            }
        }
    }
    settings.setValue("openTabs", names);
    settings.setValue("activeTab", activeIndex);
    settings.setValue("geometry", saveGeometry());
    settings.setValue("windowState", saveState());
    settings.setValue("fps", fps);
    settings.setValue("fullSeconds", fullSeconds);
    settings.setValue("quality", quality);
    settings.setValue("imageMode", mode);
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    if (closing) {
        event->ignore();
        return;
    }
    bool media = false;
    for (auto* t: sessions) {
        media |= t->media->hasImage();
    }
    if (media &&
        QMessageBox::question(this, "Quit", "Unmount all ISOs and quit?") !=
            QMessageBox::Yes)
    {
        event->ignore();
        return;
    }
    saveSettings();
    closing = true;
    for (auto* t: sessions) {
        t->media->unmount();
        t->session->close();
    }
    aten::Session::waitForShutdown(findChildren<aten::Session*>());
    event->accept();
}
