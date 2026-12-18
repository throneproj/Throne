#pragma once

namespace MotionPrefs {
    // The Animations setting, off while the system asks for reduced motion. Cheap: call it at every event that would animate.
    bool enabled();

    // Windows "Show animations", macOS "Reduce motion"; on Linux the KDE or GNOME setting, read once until refreshSystem().
    bool systemReducesMotion();

    // Makes the next systemReducesMotion() read the desktop setting again.
    void refreshSystem();
}
