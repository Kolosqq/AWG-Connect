#include <roapi.h>
#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Management.Deployment.h>
#include <winrt/Windows.Storage.h>

#include "codexPackageFolders.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <optional>

#include "core/utils/appSelection.h"

#pragma comment(lib, "windowsapp.lib")

namespace
{
    template<typename Visitor> void visitRegisteredPackages(Visitor visit, const QStringList &families = { })
    {
        const HRESULT initialized = RoInitialize(RO_INIT_MULTITHREADED);
        if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) {
            return;
        }
        const auto apartment = qScopeGuard([initialized] {
            if (SUCCEEDED(initialized)) {
                RoUninitialize();
            }
        });
        try {
            const winrt::Windows::Management::Deployment::PackageManager manager;
            const auto visitPackages = [&](const auto &packages) {
                for (const auto &package : packages) {
                    try {
                        visit(package);
                    } catch (const winrt::hresult_error &) {
                        // A package can be removed while Windows enumerates it.
                    }
                }
            };
            if (families.isEmpty()) {
                visitPackages(manager.FindPackagesForUser(L""));
                return;
            }
            for (const auto &family : families) {
                try {
                    visitPackages(manager.FindPackagesForUser(L"", winrt::hstring(family.toStdWString())));
                } catch (const winrt::hresult_error &) {
                    // A lookup can fail while a package is being replaced.
                }
            }
        } catch (const winrt::hresult_error &) {
            return;
        }
    }

    QString packageFolder(const winrt::Windows::ApplicationModel::Package &package)
    {
        const auto path = QDir::fromNativeSeparators(QString::fromWCharArray(package.InstalledLocation().Path().c_str()));
        const QFileInfo folder(path);
        if (!folder.isAbsolute() || folder.dir().dirName().compare("WindowsApps", Qt::CaseInsensitive) != 0
            || folder.fileName().compare(QString::fromWCharArray(package.Id().FullName().c_str()), Qt::CaseInsensitive)
                    != 0) {
            return { };
        }
        return path + '/';
    }

    QString familyKey(const QString &path)
    {
        static const QRegularExpression package(
                R"(^([A-Z]:/(?:[^/]+/)*WindowsApps/)(OpenAI\.Codex|OpenAI\.CodexPrimaryRuntime\.v[0-9]+(?:-[0-9]+){3})_[0-9]+(?:\.[0-9]+){3}_(x64|x86|arm64|neutral)__([a-z0-9]{13})/$)",
                QRegularExpression::CaseInsensitiveOption);
        const auto match = package.match(path);
        if (!match.hasMatch()) {
            return { };
        }
        // Codex Runtime includes its build number in the package name as well as the package version.
        const QString name = match.captured(2).section(".v", 0, 0, QString::SectionCaseInsensitiveSeps);
        return (match.captured(1) + name + '_' + match.captured(3) + '_' + match.captured(4)).toCaseFolded();
    }
    bool isCodexPresetFolder(const QString &folder)
    {
        const QString key = familyKey(folder);
        const QString identity = key.mid(key.lastIndexOf('/') + 1);
        return (identity.startsWith("openai.codex_") && identity.endsWith("_2p2nqsd0c76g0"))
                || (identity.startsWith("openai.codexprimaryruntime_") && identity.endsWith("_3k8sg7r9htsxt"));
    }
}

QStringList codexPackageFolders::registeredFolders()
{
    QStringList folders;
    visitRegisteredPackages([&](const auto &package) {
        const QString name = QString::fromWCharArray(package.Id().Name().c_str());
        if (name != "OpenAI.Codex" && !name.startsWith("OpenAI.CodexPrimaryRuntime.v")) {
            return;
        }
        const QString folder = packageFolder(package);
        if (!folder.isEmpty()) {
            folders.append(folder);
        }
    });
    folders.sort(Qt::CaseInsensitive);
    return folders;
}

QList<windowsAppPackages::Package> windowsAppPackages::installed()
{
    QList<Package> packages;
    visitRegisteredPackages([&](const auto &package) {
        if (package.IsFramework() || package.IsResourcePackage()) {
            return;
        }
        const QString folder = packageFolder(package);
        if (folder.isEmpty()) {
            return;
        }
        const auto id = package.Id();
        static const bool supportsAppList = winrt::Windows::Foundation::Metadata::ApiInformation::IsMethodPresent(
                L"Windows.ApplicationModel.Package", L"GetAppListEntries");
        QString name;
        if (supportsAppList) {
            const auto entries = package.GetAppListEntries();
            if (entries.Size() == 0) {
                return;
            }
            name = QString::fromWCharArray(entries.GetAt(0).DisplayInfo().DisplayName().c_str());
        } else {
            name = QString::fromWCharArray(package.DisplayName().c_str());
        }
        if (name.isEmpty()) {
            name = QString::fromWCharArray(id.Name().c_str());
        }
        packages.append({ QString::fromWCharArray(id.FamilyName().c_str()), name, folder });
    });
    return packages;
}

QStringList windowsAppPackages::folders(const QStringList &families, bool includeCodexPreset)
{
    if (families.isEmpty() && !includeCodexPreset) {
        return { };
    }
    QList<Package> packages;
    visitRegisteredPackages(
            [&](const auto &package) {
                const QString family = QString::fromWCharArray(package.Id().FamilyName().c_str());
                if (families.contains(family, Qt::CaseInsensitive)
                    || (includeCodexPreset && family.startsWith("OpenAI.Codex", Qt::CaseInsensitive))) {
                    packages.append({ family, { }, packageFolder(package) });
                }
            },
            includeCodexPreset ? QStringList { } : families);
    return folders(families, packages, includeCodexPreset);
}

QStringList windowsAppPackages::folders(const QStringList &families, const QList<Package> &packages,
                                        bool includeCodexPreset)
{
    QStringList paths;
    for (const auto &package : packages) {
        if (!package.folder.isEmpty()
            && (families.contains(package.family, Qt::CaseInsensitive)
                || (includeCodexPreset && isCodexPresetFolder(package.folder)))
            && !paths.contains(package.folder, Qt::CaseInsensitive)) {
            paths.append(package.folder);
        }
    }
    paths.sort(Qt::CaseInsensitive);
    return paths;
}

QVector<amnezia::InstalledAppInfo> codexPackageFolders::currentSelection(const QVector<amnezia::InstalledAppInfo> &saved,
                                                                         const std::function<QStringList()> &lookup)
{
    QVector<amnezia::InstalledAppInfo> result;
    std::optional<QStringList> registered;
    QSet<QString> included;
    for (const auto &entry : saved) {
        const QString path = appSelection::localPath(entry.appPath);
        const QString key = familyKey(path);
        if (key.isEmpty()) {
            result.append(entry);
            continue;
        }
        if (!registered) {
            registered = lookup();
        }
        QStringList versions;
        for (const auto &folder : *registered) {
            if (familyKey(folder) == key) {
                versions.append(folder);
            }
        }
        // An earlier version can still have running processes while Windows stages the update.
        if (versions.isEmpty() || QFileInfo(path).isDir()) {
            versions.append(path);
        }
        for (const auto &folder : versions) {
            const QString normalized = folder.toCaseFolded();
            if (!included.contains(normalized)) {
                auto app = entry;
                app.appPath = folder;
                app.appName = QDir(folder).dirName();
                result.append(app);
                included.insert(normalized);
            }
        }
    }
    return result;
}
