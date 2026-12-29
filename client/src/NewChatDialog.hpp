#pragma once

#include <QDialog>
#include <QString>

class QLabel;
class QLineEdit;
class QPushButton;

namespace templar::client {

// Abre un chat 1-a-1. No se cierra al pulsar Crear: emite submitted() y espera
// a que MainWindow pregunte al servidor. Si el usuario existe se le llama a
// accept(); si no, a showError(), y se puede corregir el nombre aqui mismo.
class NewChatDialog : public QDialog {
  Q_OBJECT

 public:
  explicit NewChatDialog(QWidget* parent = nullptr);

  void showError(const QString& message);

 signals:
  void submitted(const QString& username);

 private:
  void submit();

  QLineEdit* userEdit_;
  QLabel* errorLabel_;
  QPushButton* createButton_;
};

}  // namespace templar::client
