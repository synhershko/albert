// SPDX-FileCopyrightText: 2022-2025 Manuel Schneider

#include "qiconengineadapter.h"
#include "icon.h"
class QPainter;
using namespace std;

QIconEngineAdapter::QIconEngineAdapter(unique_ptr<albert::Icon> icon) :
    icon_(::move(icon))
{}

QIconEngineAdapter::~QIconEngineAdapter() {}

QSize QIconEngineAdapter::actualSize(const QSize &device_dependent_size, QIcon::Mode, QIcon::State)
{
    return device_dependent_size;
}

QPixmap QIconEngineAdapter::pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state)
{
    return scaledPixmap(size, mode, state, 1.0);
}

QPixmap QIconEngineAdapter::scaledPixmap(const QSize &size, QIcon::Mode, QIcon::State, qreal scale)
{
    // Before Qt 6.8 QIcon passes physical pixels here. Icon::pixmap expects
    // logical pixels and applies the device pixel ratio itself.
#if QT_VERSION < QT_VERSION_CHECK(6, 8, 0)
    return icon_->pixmap(size / scale, scale);
#else
    return icon_->pixmap(size, scale);
#endif
}

void QIconEngineAdapter::paint(QPainter *painter, const QRect &rect, QIcon::Mode, QIcon::State)
{
    icon_->paint(painter, rect);
}

QString QIconEngineAdapter::iconName() { return icon_->toUrl(); }

QIconEngine* QIconEngineAdapter::clone() const { return new QIconEngineAdapter(icon_->clone()); }

bool QIconEngineAdapter::isNull() { return icon_->isNull(); }
