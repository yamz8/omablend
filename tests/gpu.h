#pragma once

#include <QTest>

// A test that draws needs a GPU renderer. Without one it says so and is
// skipped, except where OMABLEND_TEST_GPU says there is one, as on GitHub,
// which draws with a software driver: there, a picture that can't be drawn is
// a failure, so these checks never go missing unnoticed.
#define SKIP_WITHOUT_GPU(message)                                                                                                       \
    do {                                                                                                                                \
        if (qEnvironmentVariableIsSet("OMABLEND_TEST_GPU"))                                                                             \
            QFAIL(message);                                                                                                             \
        QSKIP(message);                                                                                                                 \
    } while (false)
