#include <albert/icon.h>
#include <QApplication>
#include <QIcon>
#include <QImage>
#include <QTemporaryDir>
#include <QTest>

using albert::Icon;
using namespace Qt::StringLiterals;

class IconTests : public QObject
{
    Q_OBJECT

private slots:
    void pixmap_size_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<qreal>("dpr");
        QTest::addColumn<int>("extent");
        QStringList kinds{"claude", "trigger", "raster", "svg", "composed"};
#ifdef TEST_TIMEZONES_ICON
        kinds.append("timezones");
#endif
        for (const auto &kind : kinds)
            for (const qreal dpr : {1.0, 1.25, 1.5, 2.0, 3.0})
                for (const int extent : {36, 39})
                    QTest::newRow(qPrintable(QString("%1-%2@%3").arg(kind).arg(extent).arg(dpr)))
                        << kind << dpr << extent;
    }

    void pixmap_size()
    {
        QFETCH(QString, kind);
        QFETCH(qreal, dpr);
        QFETCH(int, extent);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("icon.png");
        QImage image(128, 128, QImage::Format_ARGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(path));

        auto source = kind == "claude" ? Icon::grapheme(u"✳"_s)
                    : kind == "trigger" ? Icon::grapheme(u"🚀"_s)
                    : kind == "raster" ? Icon::image(path)
                    : kind == "timezones" ? Icon::image(u":timezones"_s)
                    : kind == "svg" ? Icon::image(u":/icons/fallback/scalable/albert.svg"_s)
                    : Icon::composed(Icon::grapheme(u"🧩"_s), Icon::grapheme(u"✅"_s));
        QVERIFY(!source->isNull());
        const QSize size(extent, extent);
        const auto expected = source->pixmap(size, dpr);
        const auto icon = Icon::qIcon(std::move(source));
        QVERIFY(!icon.isNull());
        QVERIFY(!icon.name().isEmpty());
        const auto actual = icon.pixmap(size, dpr);
        QVERIFY(!actual.isNull());
        QCOMPARE(actual.size(), expected.size());
        QCOMPARE(actual.devicePixelRatio(), expected.devicePixelRatio());
        QCOMPARE(actual.toImage(), expected.toImage());
    }
};

QTEST_MAIN(IconTests)
#include "icontest.moc"
