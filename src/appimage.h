#pragma once

// An AppImage is a file that can lie anywhere, so nothing puts Modbox in the menu or leads nxm:// links to
// it. This does, and follows the file when it was moved. Does nothing for an installed Modbox.
void registerAppImage();
