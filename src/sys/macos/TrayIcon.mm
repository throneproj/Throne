#include "include/ui/widget/TrayIcon.hpp"

#include <QDebug>
#include <QImage>

#import <AppKit/AppKit.h>

namespace {
    constexpr int kStatusIconPoints = 18;

    NSStatusItem *item(void *statusItem) { return static_cast<NSStatusItem *>(statusItem); }
}

@interface TrayDockDelegate : NSObject <NSApplicationDelegate> {
@public
    TrayIcon *owner;
}
@end

@implementation TrayDockDelegate
- (BOOL)applicationShouldHandleReopen:(NSApplication *)sender hasVisibleWindows:(BOOL)flag {
    Q_UNUSED(sender)
    Q_UNUSED(flag)
    if (!owner) return YES;
    emit owner->dockIconClicked();
    return NO;
}
@end

TrayIcon::TrayIcon(QObject *parent) : QObject(parent) {
    NSStatusItem *statusItem = [[NSStatusBar.systemStatusBar statusItemWithLength:NSSquareStatusItemLength] retain];
    statusItem.visible = NO;
    m_statusItem = statusItem;

    TrayDockDelegate *dockDelegate = [[TrayDockDelegate alloc] init];
    dockDelegate->owner = this;
    m_dockDelegate = dockDelegate;
    SEL setReflectionDelegate = NSSelectorFromString(@"setReflectionDelegate:");
    if ([NSApp.delegate respondsToSelector:setReflectionDelegate])
        [NSApp.delegate performSelector:setReflectionDelegate withObject:dockDelegate];
    else
        qWarning() << "TrayIcon: the Qt application delegate has no reflection delegate, Dock clicks will not show the window";
}

TrayIcon::~TrayIcon() {
    [NSStatusBar.systemStatusBar removeStatusItem:item(m_statusItem)];
    [item(m_statusItem) release];
    TrayDockDelegate *dockDelegate = static_cast<TrayDockDelegate *>(m_dockDelegate);
    dockDelegate->owner = nullptr;
    [dockDelegate release];
}

void TrayIcon::setIcon(const QIcon &icon) {
    NSImage *image = [[NSImage alloc] initWithSize:NSMakeSize(kStatusIconPoints, kStatusIconPoints)];
    for (const qreal dpr : {1.0, 2.0}) {
        const QImage qimg = icon.pixmap(QSize(kStatusIconPoints, kStatusIconPoints), dpr).toImage();
        if (qimg.isNull()) continue;
        CGImageRef cgImage = qimg.toCGImage();
        if (!cgImage) continue;
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithCGImage:cgImage];
        CGImageRelease(cgImage);
        if (!rep) continue;
        rep.size = NSMakeSize(kStatusIconPoints, kStatusIconPoints);
        [image addRepresentation:rep];
        [rep release];
    }
    [image setTemplate:icon.isMask()];
    item(m_statusItem).button.image = image;
    [image release];
}

void TrayIcon::setToolTip(const QString &text) {
    item(m_statusItem).button.toolTip = text.toNSString();
}

void TrayIcon::setContextMenu(QMenu *menu) {
    item(m_statusItem).menu = menu ? menu->toNSMenu() : nil;
}

void TrayIcon::setVisible(bool visible) {
    m_visible = visible;
    item(m_statusItem).visible = visible;
}

bool TrayIcon::isVisible() const {
    return m_visible;
}
