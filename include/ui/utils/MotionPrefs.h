#pragma once

namespace MotionPrefs {
    // The Animations setting, off while the system asks for reduced motion. Cheap: call it at every event that would animate.
    bool enabled();

    // The profile table's Refined style (settings value 1); Classic otherwise.
    bool refinedTable();

    // Windows "Show animations", macOS "Reduce motion"; on Linux the KDE or GNOME setting, read once until refreshSystem().
    bool systemReducesMotion();

    // Makes the next systemReducesMotion() read the desktop setting again.
    void refreshSystem();
}
