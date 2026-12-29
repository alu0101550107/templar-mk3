#include "NewChatDialog.hpp"

#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace templar::client {

NewChatDialog::NewChatDialog(QWidget* parent) : QDialog(parent) {
  setWindowTitle(tr("Nuevo chat"));
  setModal(true);
  setMinimumWidth(400);

  auto* layout = new QVBoxLayout(this);

  layout->addWidget(new QLabel(tr("Usuario:")));
  userEdit_ = new QLineEdit();
  userEdit_->setObjectName("newChatUserEdit");
  layout->addWidget(userEdit_);

  errorLabel_ = new QLabel();
  errorLabel_->setObjectName("newChatErrorLabel");
  errorLabel_->setProperty("role", "error");
  errorLabel_->setTextFormat(Qt::PlainText);
  errorLabel_->setWordWrap(true);
  errorLabel_->setVisible(false);
  layout->addWidget(errorLabel_);

  auto* buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
  buttonBox->setObjectName("newChatDialogButtons");
  createButton_ = buttonBox->button(QDialogButtonBox::Ok);
  createButton_->setText(tr("Crear"));
  createButton_->setProperty("filled", true);
  buttonBox->button(QDialogButtonBox::Cancel)->setText(tr("Cancelar"));
  connect(buttonBox, &QDialogButtonBox::accepted, this, &NewChatDialog::submit);
  connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
  layout->addWidget(buttonBox);
}

void NewChatDialog::submit() {
  const QString name = userEdit_->text().trimmed();
  if (name.isEmpty()) return;
  errorLabel_->setVisible(false);
  createButton_->setEnabled(false);
  createButton_->setText(tr("Buscando..."));
  emit submitted(name);
}

void NewChatDialog::showError(const QString& message) {
  createButton_->setEnabled(true);
  createButton_->setText(tr("Crear"));
  errorLabel_->setText(message);
  errorLabel_->setVisible(true);
  userEdit_->selectAll();
  userEdit_->setFocus();
}

}  // namespace templar::client
