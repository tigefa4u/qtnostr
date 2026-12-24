#pragma once

#include <QStringList>

// Commands that need no window, so an agent or a script can read and change
// the identity, relays, and published notes. The GUI stays behind `open` or
// no arguments.
class Cli {
public:
    static bool wantsGui(const QStringList &arguments);
    static int run(const QStringList &arguments);
};
