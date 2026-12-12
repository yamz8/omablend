#pragma once

// Registers the app's C++ types for `import Omablend`. The app and every test
// that loads QML call it once, before the engine loads anything.
void registerQmlTypes();
