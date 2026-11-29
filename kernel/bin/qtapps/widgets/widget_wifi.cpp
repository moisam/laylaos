#include <QApplication>
#include <QSystemTrayIcon>
#include <QMenu>
#include <QTimer>
#include <QLocalSocket>
#include <QString>
#include <QIcon>
#include <QInputDialog>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QAction>
#include <QProcess>
#include <QThread>

#include <algorithm>

#define WLAN_SOCK_PATH          "/var/run/wlan.sock"
#define WLAN_DAEMON_BIN         "/bin/wlan-ctrl"


struct NetworkEntry
{
    int index;
    int signalDbm;
    int signalPct;
    bool encrypted;
    QString ssid;
};


class WifiTrayWidget : public QSystemTrayIcon
{
public:
    explicit WifiTrayWidget(QObject *parent = nullptr);
    ~WifiTrayWidget() override = default;

private:
    void pollStatus();
    void onMenuAboutToShow();
    void onTriggerScan();
    void onDisconnectClicked();
    void onNetworkSelected(int index, const QString &ssid, bool encrypted);
    void refreshMenuInPlace();
    void rebuildMenu();

    int dbmToPercent(int dbm) const;
    QString sendDaemonCommand(const QString &cmd);
    QIcon renderSignalIcon(int bars, bool connected, bool error);

    QMenu *m_menu;
    QTimer *m_pollTimer;
    QString m_currentState;
    QString m_currentSsid;
    QString m_lastError;
    int m_currentSignal;
    bool m_firstRun;
    bool m_showHidden;
    bool m_showAll;
    bool m_busy;
    bool m_rebuildingMenu;
};


WifiTrayWidget::WifiTrayWidget(QObject *parent)
    : QSystemTrayIcon(parent),
      m_menu(new QMenu()),
      m_pollTimer(new QTimer(this)),
      m_currentState("DISCONNECTED"),
      m_currentSignal(-100),
      m_showHidden(false),
      m_showAll(false),
      m_firstRun(true),
      m_busy(false),
      m_rebuildingMenu(false)
{
    //setContextMenu(m_menu);
    setIcon(renderSignalIcon(0, false, false));
    setToolTip("Wi-Fi: Initializing...");

    connect(m_menu, &QMenu::aboutToShow, this, [this]() { onMenuAboutToShow(); });
    connect(m_pollTimer, &QTimer::timeout, this, [this]() { pollStatus(); });

    connect(this, &QSystemTrayIcon::activated, this,
            [this](QSystemTrayIcon::ActivationReason reason)
            {
                if(reason == QSystemTrayIcon::Trigger)
                {
                    if(!m_menu->isVisible())
                    {
                        QRect iconGeometry = this->geometry();

                        int targetX = iconGeometry.x() - (m_menu->width() / 2);
                        int targetY = iconGeometry.y() - m_menu->height() - 5;

                        m_menu->popup(QPoint(targetX, targetY));
                    }
                    else
                    {
                        //m_menu->hide();
                    }
                }
            });

    // poll the server every 2 secs
    m_pollTimer->start(2000);
    pollStatus();
}

int WifiTrayWidget::dbmToPercent(int dbm) const
{
    if(dbm <= -100) return 0;
    if(dbm >= -50)  return 100;
    return 2 * (dbm + 100);
}

QString WifiTrayWidget::sendDaemonCommand(const QString &cmd)
{
    QLocalSocket sock;
    sock.connectToServer(WLAN_SOCK_PATH);

    {
    if(!sock.waitForConnected(300))
        // Daemon is not running or crashed -> start it and retry once
        if(QProcess::startDetached(WLAN_DAEMON_BIN, QStringList() << "--foreground"))
        {
            QThread::msleep(150);
            sock.connectToServer(WLAN_SOCK_PATH);
        }

        if (!sock.waitForConnected(400))
        {
            return "ERROR=DAEMON_OFFLINE\n";
        }
    }

    QByteArray payload = (cmd + "\n").toUtf8();
    sock.write(payload);
    sock.waitForBytesWritten(300);

    bool isResultsCmd = cmd.startsWith("RESULTS");
    int readTimeoutMs = isResultsCmd ? 8000 : 500;
    QString response;

    while(sock.waitForReadyRead(readTimeoutMs))
    {
        response += QString::fromUtf8(sock.readAll());

        if(response.endsWith("END\n") ||
            (cmd != "RESULTS" && response.endsWith('\n')))
        {
            break;
        }
    }

    sock.disconnectFromServer();
    return response;
}

void WifiTrayWidget::pollStatus()
{
    if(m_busy)
    {
        return;
    }

    m_busy = true;
    QString resp = sendDaemonCommand("STATUS");
    m_busy = false;

    QStringList lines = resp.split('\n', Qt::SkipEmptyParts);

    QString state = "OFFLINE";
    QString ssid;
    QString error;
    int signal = -100;

    for(const QString &line : lines)
    {
        if(line.startsWith("STATE="))       state  = line.mid(6);
        else if(line.startsWith("SSID="))   ssid   = line.mid(5);
        else if(line.startsWith("SIGNAL=")) signal = line.mid(7).toInt();
        else if(line.startsWith("ERROR="))  error  = line.mid(6);
    }

    m_currentState = state;
    m_currentSsid = ssid;
    m_currentSignal = signal;
    m_lastError = error;

    int bars = 0;
    int pct = dbmToPercent(signal);

    if (pct >= 75)      bars = 4;
    else if (pct >= 50) bars = 3;
    else if (pct >= 25) bars = 2;
    else if (pct > 0)   bars = 1;

    if(state == "CONNECTED")
    {
        setIcon(renderSignalIcon(bars, true, false));
        setToolTip(QString("Connected: %1 (%2 dBm)").arg(ssid).arg(signal));
    }
    else if(state == "CONNECTING")
    {
        setIcon(renderSignalIcon(2, false, false));
        setToolTip(QString("Connecting to %1...").arg(ssid));
    }
    else if(state == "ERROR" || state == "OFFLINE")
    {
        setIcon(renderSignalIcon(0, false, true));
        setToolTip(QString("Wi-Fi Error: %1").arg(error.isEmpty() ? state : error));
    }
    else
    {
        setIcon(renderSignalIcon(0, false, false));
        setToolTip("Wi-Fi: Disconnected");

        if(m_firstRun)
        {
            m_firstRun = false;
            onTriggerScan();
        }
    }
}

static QAction *addLightGreySeparator(QMenu *menu)
{
    QAction *sep = menu->addSeparator();
    menu->setStyleSheet(
        "QMenu::separator {"
        "  height: 1px;"
        "  background: #b0b0b0;"
        "  margin: 4px 8px;"
        "}"
    );
    return sep;
}

void WifiTrayWidget::onMenuAboutToShow()
{
    rebuildMenu();
}

void WifiTrayWidget::refreshMenuInPlace()
{
    QPoint pos = m_menu->pos();
    bool wasVisible = m_menu->isVisible();

    rebuildMenu();

    if(wasVisible)
    {
        QTimer::singleShot(0, this, [this, pos]()
        {
            if(!m_menu->isVisible())
            {
                m_menu->popup(pos);
            }
        });
    }
}

void WifiTrayWidget::rebuildMenu()
{
    // show networks greater than 35% by default
    const int MIN_STRONG_SIGNAL_PCT = 35;

    if(m_rebuildingMenu)
    {
        return;
    }

    m_rebuildingMenu = true;
    m_menu->clear();

    // status header with signal percentage
    int curPct = dbmToPercent(m_currentSignal);
    QString statusText = (m_currentState == "CONNECTED")
        ? QString("Connected: %1 (%2%)").arg(m_currentSsid).arg(curPct)
        : QString("Status: %1").arg(m_currentState);

    QAction *statusAct = m_menu->addAction(statusText);
    statusAct->setEnabled(false);

    if(m_currentState == "CONNECTED")
    {
        QFont boldFont = statusAct->font();
        boldFont.setBold(true);
        statusAct->setFont(boldFont);
    }

    if(!m_lastError.isEmpty() && m_lastError != "NONE")
    {
        QAction *errAct = m_menu->addAction("Error: " + m_lastError);
        errAct->setEnabled(false);
    }

    if(m_currentState == "CONNECTED" || m_currentState == "CONNECTING")
    {
        QAction *discAct = m_menu->addAction("Disconnect");
        connect(discAct, &QAction::triggered, this, [this]() { onDisconnectClicked(); });
    }

    addLightGreySeparator(m_menu);

    // scan menu action
    QAction *scanAct = m_menu->addAction("Scan for Networks...");
    connect(scanAct, &QAction::triggered, this, [this]() { onTriggerScan(); });

    QAction *hiddenAct = m_menu->addAction("Show Hidden Networks");
    hiddenAct->setCheckable(true);
    hiddenAct->setChecked(m_showHidden);
    connect(hiddenAct, &QAction::toggled, this, [this](bool checked)
    {
        if(m_showHidden != checked)
        {
            m_showHidden = checked;
            refreshMenuInPlace();
        }
    });

    addLightGreySeparator(m_menu);

    // network list
    QString queryCmd = m_showHidden ? "RESULTS HIDDEN" : "RESULTS";
    QString res = sendDaemonCommand(queryCmd);
    QStringList lines = res.split('\n', Qt::SkipEmptyParts);

    QList<NetworkEntry> entries;
    for(const QString &line : lines)
    {
        if(line.startsWith("COUNT=") || line.startsWith("AGE=") || line == "END") continue;

        // Format: idx|bssid|freq|signal|WPA2/OPEN|ssid
        QStringList parts = line.split('|');
        if(parts.size() < 6) continue;

        NetworkEntry item;
        item.index = parts[0].toInt();
        item.signalDbm = parts[3].toInt();
        item.signalPct = dbmToPercent(item.signalDbm);
        item.encrypted = (parts[4] == "WPA2");
        item.ssid = parts[5];
        entries.append(item);
    }

    // sort strongest signal first
    std::sort(entries.begin(), entries.end(), [](const NetworkEntry &a, const NetworkEntry &b)
    {
        if(a.signalPct != b.signalPct) return a.signalPct > b.signalPct;
        return a.signalDbm > b.signalDbm;
    });

    int hiddenBySignalCount = 0;
    bool addedAny = false;

    for(const NetworkEntry &item : entries)
    {
        if(!m_showAll && item.signalPct <= MIN_STRONG_SIGNAL_PCT)
        {
            hiddenBySignalCount++;
            continue;
        }

        QString label = QString("%1  (%2%) %3")
            .arg(item.ssid)
            .arg(item.signalPct)
            .arg(item.encrypted ? "" : "(Open)");

        int idx = item.index;
        bool enc = item.encrypted;
        QString ssid = item.ssid;

        QAction *netAct = m_menu->addAction(label);
        connect(netAct, &QAction::triggered, this, [this, idx, ssid, enc]()
        {
            onNetworkSelected(idx, ssid, enc);
        });

        addedAny = true;
    }

    if(!addedAny)
    {
        QString emptyMsg = (hiddenBySignalCount > 0)
            ? "No strong networks found"
            : "No networks found (Click Scan)";
        QAction *noneAct = m_menu->addAction(emptyMsg);
        noneAct->setEnabled(false);
    }

    if(hiddenBySignalCount > 0 || m_showAll)
    {
        addLightGreySeparator(m_menu);
        QString allLabel = m_showAll ? "Show strong only" : "Show all";
        QAction *showAllAct = m_menu->addAction(allLabel);
        connect(showAllAct, &QAction::triggered, this, [this]()
        {
            m_showAll = !m_showAll;
            refreshMenuInPlace();
        });
    }

    m_rebuildingMenu = false;
}

void WifiTrayWidget::onTriggerScan()
{
    setToolTip("Wi-Fi: Scanning...");
    sendDaemonCommand("SCAN");
}

void WifiTrayWidget::onDisconnectClicked()
{
    sendDaemonCommand("DISCONNECT");
    pollStatus();
}

void WifiTrayWidget::onNetworkSelected(int index, const QString &ssid, bool encrypted)
{
    if(m_busy)
    {
        return;
    }

    m_pollTimer->stop();

    QString pass;
    if(encrypted)
    {
        bool ok = false;
        pass = QInputDialog::getText(nullptr, "Wi-Fi Password",
                                     QString("Enter WPA2 password for '%1':").arg(ssid),
                                     QLineEdit::Password, "", &ok);

        if(!ok || pass.isEmpty())
        {
            m_pollTimer->start(2000);
            return;
        }
    }

    m_busy = true;
    QString cmd = QString("CONNECT %1 %2").arg(index).arg(pass);
    sendDaemonCommand(cmd);
    m_busy = false;

    pollStatus();
    m_pollTimer->start(2000);
}

QIcon WifiTrayWidget::renderSignalIcon(int bars, bool connected, bool error)
{
    QPixmap pix(22, 22);
    pix.fill(Qt::transparent);

    QPainter p(&pix);
    p.setRenderHint(QPainter::Antialiasing, false);

    for(int i = 0; i < 4; i++)
    {
        int barH = 4 + (i * 4);
        int x = 2 + (i * 5);
        int y = 20 - barH;

        if(connected && i < bars)
        {
            p.fillRect(x, y, 3, barH, QColor(0, 200, 120));
        }
        else
        {
            p.fillRect(x, y, 3, barH, QColor(120, 120, 120));
        }
    }

    if(error)
    {
        p.setPen(QPen(Qt::red, 2));
        p.drawLine(14, 2, 20, 8);
        p.drawLine(20, 2, 14, 8);
    }

    return QIcon(pix);
}


int main(int argc, char *argv[])
{
    // this must be called before Qt initialises the system layer
    setenv("QT_LAYLAOS_THEME", "dark", 1);

    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);

    QObject::connect(&app, &QCoreApplication::aboutToQuit, []() {
        qDebug("wdget_wifi: aboutToQuit() triggered");
    });

    WifiTrayWidget *trayIcon = new WifiTrayWidget();

    trayIcon->show();

    return app.exec();
}

