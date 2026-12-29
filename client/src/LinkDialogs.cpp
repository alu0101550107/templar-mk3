#include "LinkDialogs.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

namespace templar::client {

LinkCodeDialog::LinkCodeDialog(const QString& code, int devicesOnline, QWidget* parent)
    : QDialog(parent) {
  setWindowTitle(tr("Vincular este dispositivo"));
  auto* layout = new QVBoxLayout(this);

  auto* text = new QLabel(tr("La contrasena es correcta, pero este dispositivo es nuevo en tu "
                             "cuenta. Abre Templar en otro que ya uses y escribe alli este codigo:"));
  text->setWordWrap(true);
  layout->addWidget(text);

  auto* codeLabel = new QLabel(code);
  codeLabel->setObjectName("linkCodeLabel");
  codeLabel->setProperty("role", "code");
  codeLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  codeLabel->setAlignment(Qt::AlignCenter);
  codeLabel->setMargin(16);
  layout->addWidget(codeLabel);

  auto* hint = new QLabel(
      (devicesOnline > 0 ? tr("Esperando a que lo apruebes...")
                         : tr("Ahora mismo no tienes ninguno conectado: abrelo y te lo pedira.")) +
      " " + tr("No se lo digas a nadie: con el se entra en tu cuenta."));
  hint->setWordWrap(true);
  layout->addWidget(hint);

  auto* row = new QHBoxLayout();
  auto* lost = new QPushButton(tr("He perdido los demas"));
  lost->setObjectName("linkResetButton");
  lost->setAutoDefault(false);
  auto* cancel = new QPushButton(tr("Cancelar"));
  row->addWidget(lost);
  row->addStretch(1);
  row->addWidget(cancel);
  layout->addLayout(row);

  connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
  connect(lost, &QPushButton::clicked, this, [this] {
    const auto answer = QMessageBox::warning(
        this, tr("He perdido los demas"),
        tr("Tu cuenta empezara con claves nuevas en este dispositivo. Los demas quedaran "
           "desvinculados, los mensajes que no hayas leido se perderan y a tus contactos les "
           "saldra un aviso de que tus claves han cambiado. ¿Seguir?"),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer == QMessageBox::Yes) emit resetRequested();
  });
}

LinkApproveDialog::LinkApproveDialog(const QString& deviceName,
                                     std::function<bool(const QString&)> approve, QWidget* parent)
    : QDialog(parent), approve_(std::move(approve)) {
  setWindowTitle(tr("Vincular un dispositivo"));
  auto* layout = new QVBoxLayout(this);

  auto* text = new QLabel(tr("Alguien con tu contrasena quiere entrar en tu cuenta desde un "
                             "dispositivo nuevo (%1). Si eres tu, escribe el codigo que ensena. "
                             "Si no, rechazalo y cambia de contrasena.")
                              .arg(deviceName));
  text->setTextFormat(Qt::PlainText);
  text->setWordWrap(true);
  layout->addWidget(text);

  codeEdit_ = new QLineEdit();
  codeEdit_->setObjectName("linkCodeEdit");
  codeEdit_->setPlaceholderText("XXXX-XXXX-XXXX");
  layout->addWidget(codeEdit_);

  errorLabel_ = new QLabel(tr("Ese no es el codigo que ensena el otro dispositivo."));
  errorLabel_->setProperty("role", "error");
  errorLabel_->setWordWrap(true);
  errorLabel_->setVisible(false);
  layout->addWidget(errorLabel_);

  auto* row = new QHBoxLayout();
  auto* rejectButton = new QPushButton(tr("Rechazar"));
  rejectButton->setAutoDefault(false);
  auto* approveButton = new QPushButton(tr("Vincular"));
  approveButton->setObjectName("linkApproveButton");
  approveButton->setDefault(true);
  row->addWidget(rejectButton);
  row->addStretch(1);
  row->addWidget(approveButton);
  layout->addLayout(row);

  connect(rejectButton, &QPushButton::clicked, this, &QDialog::reject);
  connect(approveButton, &QPushButton::clicked, this, &LinkApproveDialog::tryApprove);
}

void LinkApproveDialog::tryApprove() {
  if (approve_(codeEdit_->text())) {
    accept();
    return;
  }
  errorLabel_->setVisible(true);
  codeEdit_->selectAll();
  codeEdit_->setFocus();
}

}  // namespace templar::client
