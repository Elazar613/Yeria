// Yeria - "Check before sending": what was found (core/PreSend.h), each thing with a button that shows it and one that
// mends it. The window stays beside the document, so that the page can be seen.
#pragma once

#include "core/PreSend.h"

#include <QDialog>

#include <functional>

class QLabel;
class QScrollArea;

namespace yeria {

class SendCheckDialog : public QDialog {
    Q_OBJECT
public:
    // `mend` returns true when the document changed (then it is checked again)
    SendCheckDialog(std::function<QVector<presend::Finding>()> check, std::function<void(const presend::Finding&)> show,
                    std::function<bool(const presend::Finding&)> mend, std::function<void()> send, QWidget* parent = nullptr);
    void refresh();

private:
    std::function<QVector<presend::Finding>()> m_check;
    std::function<void(const presend::Finding&)> m_show;
    std::function<bool(const presend::Finding&)> m_mend;
    QLabel* m_summary;
    QScrollArea* m_scroll;
};

}  // namespace yeria
