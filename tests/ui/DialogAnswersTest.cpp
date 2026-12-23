// The helper that answers dialogs (DialogAnswers.h) fails a test at once
// when a dialog doesn't come or comes unexpectedly, instead of leaving one
// open until the test's timeout.

#include "DialogAnswers.h"

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

TEST(DialogAnswers, ADialogThatNeverComesFailsAndALaterOneIsClosed) {
    Answers answers{ { click(QStringLiteral("OK")) } };
    EXPECT_NONFATAL_FAILURE(answers.during([] {}), "fewer dialogs than expected");
    QElapsedTimer open;
    open.start();
    QMessageBox late(QMessageBox::Question, QStringLiteral("Late"), QStringLiteral("Save it first?"),
                     QMessageBox::Save | QMessageBox::Discard);
    EXPECT_NONFATAL_FAILURE(late.exec(), "a dialog nobody answers: QMessageBox \"Save it first?\"");
    EXPECT_LT(open.elapsed(), 10000);
}
