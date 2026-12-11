#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QImage>
#include <QList>
#include <QPdfDocument>
#include <QRect>
#include <QSizeF>
#include <QString>
#include <QTemporaryDir>
#include <functional>

namespace Reader {

struct PdfComparisonInput
{
    QString path;
    QString name;
    QByteArray preview;
    QDateTime expectedModified{};
    qint64 expectedSize = -1;
};

enum class PdfPageChange { Unchanged, Modified, Resized, Added, Removed };

struct PdfPageDifference
{
    int before = -1;
    int after = -1;
    PdfPageChange change = PdfPageChange::Unchanged;
    QSizeF beforeSize;
    QSizeF afterSize;
};

struct PdfComparisonResult
{
    enum class Status { Complete, PasswordRequired, Cancelled, Error };
    Status status = Status::Error;
    QString error;
    QByteArray beforeHash;
    QByteArray afterHash;
    int beforeCount = 0;
    int afterCount = 0;
    QList<PdfPageDifference> pages;
};

struct PdfComparisonPreview
{
    QImage before;
    QImage after;
    QList<QRect> highlights;
    qint64 changedPixels = 0;
};

class PdfComparison
{
public:
    static constexpr int ReferenceDpi = 96;
    static constexpr int MaxImageEdge = 2048;

    PdfComparison(PdfComparisonInput before, PdfComparisonInput after, QString beforePassword);
    PdfComparisonResult compare(const QString& afterPassword, const std::function<bool()>& cancelled,
                                const std::function<void(int, int)>& progress);
    PdfComparisonPreview preview(const PdfPageDifference& page);

private:
    PdfComparisonInput m_before;
    PdfComparisonInput m_after;
    QString m_beforePassword;
    QTemporaryDir m_snapshots;
    QPdfDocument m_beforeDocument;
    QPdfDocument m_afterDocument;
    QByteArray m_beforeHash;
    QByteArray m_afterHash;
};

} // namespace Reader
