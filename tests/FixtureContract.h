#pragma once

#include <QPdfDocument>
#include <QPdfSelection>
#include <QString>
#include <initializer_list>

// Runs in the native Qt suite without adding a Python runtime dependency.
namespace PDFerTest {
inline QString fixtureContract(const QString& directory)
{
    const auto path = [&directory](const char* name) {
        return directory + QLatin1Char('/') + QString::fromUtf8(name);
    };
    for (const char* name : {"sample-rich.pdf", "sample-rich-highlight.pdf", "sample-rich-批注.pdf"}) {
        QPdfDocument document(nullptr);
        if (document.load(path(name)) != QPdfDocument::Error::None || document.pageCount() != 2)
            return QStringLiteral("Invalid rich fixture: ") + path(name);
        const QString text = document.getAllText(0).text();
        if (!text.contains(QStringLiteral("PDFer")) ||
            !text.contains(QStringLiteral("转换测试")))
            return QStringLiteral("Rich fixture title is stale: ") + path(name);
    }
    const QString encrypted = path("sample-encrypted.pdf");
    for (const QString& password : {QString(), QStringLiteral("wrong-password")}) {
        QPdfDocument document(nullptr);
        document.setPassword(password);
        if (document.load(encrypted) != QPdfDocument::Error::IncorrectPassword)
            return QStringLiteral("Encrypted fixture must reject an empty or wrong password: ") + encrypted;
    }
    QPdfDocument document(nullptr);
    document.setPassword(QStringLiteral("pdfer"));
    if (document.load(encrypted) != QPdfDocument::Error::None || document.pageCount() != 2 ||
        !document.getAllText(0).text().contains(QStringLiteral("PDF reader")))
        return QStringLiteral("Encrypted fixture must open with password pdfer: ") + encrypted;
    return {};
}
} // namespace PDFerTest
