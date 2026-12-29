#pragma once
#include <QtWidgets>

namespace dialog {
// A selector with a visible arrow under the custom Qt stylesheet.
class Choice : public QComboBox {
public:
  Choice() {
    setSizeAdjustPolicy(AdjustToMinimumContentsLengthWithIcon);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    setStyleSheet("QComboBox::down-arrow {image:none;width:0;height:0;}");
  }

protected:
  void paintEvent(QPaintEvent *event) override {
    QComboBox::paintEvent(event);
    if (!isEnabled())
      return;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(palette().color(QPalette::Text), 1.6, Qt::SolidLine,
                        Qt::RoundCap, Qt::RoundJoin));
    painter.translate(width() - 17, height() / 2);
    painter.drawPolyline(QPolygonF{{-4, -2}, {0, 2}, {4, -2}});
  }
};

inline QLabel *note(const QString &text, const char *key = "caption") {
  auto l = new QLabel(text);
  l->setTextFormat(Qt::PlainText);
  l->setWordWrap(true);
  l->setObjectName(key);
  return l;
}

// Standard message boxes enforce a fixed size on every layout request.
// A regular dialog keeps the same actions while allowing resize and restore.
class Prompt final : public QDialog {
public:
  Prompt(QWidget *parent, const QString &title, const QString &text,
         QDialogButtonBox::StandardButton action) : QDialog(parent) {
    setObjectName("prompt");
    setWindowTitle(title);
    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 8, 20, 18);
    layout->setSpacing(18);
    auto message = note(text, "promptText");
    message->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(message);
    layout->addWidget(scroll, 1);
    auto buttons = new QDialogButtonBox(action | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    auto cancel = buttons->button(QDialogButtonBox::Cancel);
    buttons->button(action)->setAutoDefault(false);
    cancel->setDefault(true);
    cancel->setFocus();
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(buttons->button(action), &QPushButton::clicked, this, &QDialog::accept);
    const int width = qMin(450, screen()->availableGeometry().width() - 24);
    const int body = qMax(48, message->heightForWidth(width - 48));
    resize(width, qMin(body + 134, screen()->availableGeometry().height() - 24));
  }
};
} // namespace dialog
