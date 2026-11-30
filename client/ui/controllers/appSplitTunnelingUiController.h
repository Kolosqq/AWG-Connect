#ifndef APPSPLITTUNNELINGUICONTROLLER_H
#define APPSPLITTUNNELINGUICONTROLLER_H

#include <QObject>
#include <QUrl>
#include <QVariant>
#include <QVector>

#include "core/controllers/appSplitTunnelingController.h"
#include "core/utils/errorCodes.h"
#include "core/utils/routeModes.h"
#include "core/utils/commonStructs.h"
#include "ui/models/appSplitTunnelingModel.h"

class AppSplitTunnelingUiController : public QObject
{
    Q_OBJECT

    Q_PROPERTY(int routeMode READ getRouteMode WRITE setRouteMode NOTIFY routeModeChanged)
    Q_PROPERTY(bool isSplitTunnelingEnabled READ isSplitTunnelingEnabled NOTIFY isSplitTunnelingEnabledChanged)
    Q_PROPERTY(bool chatGptCodexPresetEnabled READ isChatGptCodexPresetEnabled NOTIFY chatGptCodexPresetEnabledChanged)

public:
    explicit AppSplitTunnelingUiController(AppSplitTunnelingController* appSplitTunnelingController,
                                          AppSplitTunnelingModel* appSplitTunnelingModel,
                                          QObject *parent = nullptr);

public slots:
    bool addApp(const QString &appPath);
    bool addFolder(const QUrl &folder);
    bool addApps(QVector<QPair<QString, QString>> apps);
    bool removeApp(const int index);
    void toggleSplitTunneling(bool enabled);
    void setRouteMode(int routeMode);

    int getRouteMode() const;
    bool isSplitTunnelingEnabled() const;
    bool isChatGptCodexPresetEnabled() const;
    bool setChatGptCodexPresetEnabled(bool enabled);
    QVariantList windowsApplications() const;
    QStringList windowsPackageFamilies() const;
    bool setWindowsPackageFamilies(const QStringList &families);

    QStringList savedExecutablePaths() const;
    void updateModel();

signals:
    void routeModeChanged();
    void isSplitTunnelingEnabledChanged();
    void chatGptCodexPresetEnabledChanged();
    void errorOccurred(const QString &errorMessage);
    void finished(const QString &message);

private:
    AppSplitTunnelingController* m_appSplitTunnelingController;
    AppSplitTunnelingModel* m_appSplitTunnelingModel;
};

#endif // APPSPLITTUNNELINGUICONTROLLER_H
