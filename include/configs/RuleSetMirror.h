#pragma once
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QUrl>

#include "include/database/DatabaseManager.h"
#include "include/global/Const.hpp"

namespace Configs
{
    inline QString get_jsdelivr_link(QString link)
    {
        if(Configs::dataManager->settingsRepo->ruleset_mirror == Mirrors::GITHUB)
            return link;
        if(auto url = QUrl(link); url.isValid() && url.host() == "raw.githubusercontent.com")
        {
            QStringList list = url.path().split('/');
            QString result;
            switch(Configs::dataManager->settingsRepo->ruleset_mirror) {
            case Mirrors::GCORE: result = "https://gcore.jsdelivr.net/gh"; break;
            case Mirrors::QUANTIL: result = "https://quantil.jsdelivr.net/gh"; break;
            case Mirrors::FASTLY: result = "https://fastly.jsdelivr.net/gh"; break;
            case Mirrors::CDN: result = "https://cdn.jsdelivr.net/gh"; break;
            default: result = "https://testingcf.jsdelivr.net/gh";
            }

            int index = 0;
            foreach(QString item, list)
            {
                if(!item.isEmpty())
                {
                    if(index == 2)
                        result += "@" + item;
                    else
                        result += "/" + item;
                    index++;
                }
            }
            return result;
        }
        return link;
    }

    // A file script/fetch_rulesets.sh put into the package; empty when this build has none.
    inline QString bundled_preset_file(const QString &name)
    {
#ifdef Q_OS_MACOS
        const QFileInfo file(QCoreApplication::applicationDirPath() + "/../Resources/rule-sets/" + name);
#else
        const QFileInfo file(QCoreApplication::applicationDirPath() + "/rule-sets/" + name);
#endif
        return file.isFile() ? file.absoluteFilePath() : QString();
    }

    inline constexpr auto routeProfilesUrl = "https://raw.githubusercontent.com/throneproj/routeprofiles/profile/";

    // The packaged copy of one of our route profiles, as its URL serves it.
    inline QString bundled_route_profile(const QString &url)
    {
        const QString base(routeProfilesUrl);
        if (!url.startsWith(base) || url.indexOf('/', base.size()) >= 0) return {};
        QFile file(bundled_preset_file(url.mid(base.size())));
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
    }
}
