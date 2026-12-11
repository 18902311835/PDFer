#pragma once

#include <QCoreApplication>
#include <QSettings>
#include <QTranslator>
#include <QVariant>

namespace Reader {

inline QSettings languageSettings()
{
    return QSettings(QStringLiteral("PDFer"), QStringLiteral("PDFer"));
}

inline QString preferredLanguage()
{
    return languageSettings().value(QStringLiteral("language"), QStringLiteral("zh_CN")).toString();
}

inline bool usesEnglish()
{
    return QCoreApplication::instance()->property("pdferEnglish").toBool();
}

inline void installTranslation(QTranslator& translator, bool includeQtDialogs)
{
    const QByteArray override = qgetenv("PDFER_LANGUAGE");
    const bool english = override == "en"
        || (override != "zh_CN" && preferredLanguage() == QStringLiteral("en"));
    const QString catalog = english ? QStringLiteral(":/i18n/pdfer_en.qm")
        : includeQtDialogs ? QStringLiteral(":/i18n/qtbase_zh_CN.qm") : QString();
    if (!catalog.isEmpty() && translator.load(catalog)
        && QCoreApplication::installTranslator(&translator) && english) {
        QCoreApplication::instance()->setProperty("pdferEnglish", true);
    }
}

} // namespace Reader
