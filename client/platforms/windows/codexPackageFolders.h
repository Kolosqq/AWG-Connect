#pragma once

#include <QList>
#include <QStringList>
#include <QVector>
#include <functional>

#include "core/utils/commonStructs.h"

namespace codexPackageFolders
{
    QStringList presetFolders();
    QStringList registeredFolders();
    QVector<amnezia::InstalledAppInfo> currentSelection(const QVector<amnezia::InstalledAppInfo> &saved,
                                                        const std::function<QStringList()> &lookup = registeredFolders);
}

namespace windowsAppPackages
{
    struct Package
    {
        QString family;
        QString name;
        QString folder;
    };

    QList<Package> installed();
    QStringList folders(const QStringList &families);
    QStringList folders(const QStringList &families, const QList<Package> &packages);
}
