#pragma once

#include <QDialog>
#include <functional>

class QLabel;
class QLineEdit;

namespace templar::client {

// En el dispositivo nuevo: el codigo que hay que escribir en otro. Cerrarlo
// equivale a cancelar (rejected).
class LinkCodeDialog : public QDialog {
  Q_OBJECT

 public:
  LinkCodeDialog(const QString& code, int devicesOnline, QWidget* parent = nullptr);

 signals:
  // "He perdido los demas", ya confirmado.
  void resetRequested();
};

// En uno que ya esta dentro: pide el codigo del nuevo.
class LinkApproveDialog : public QDialog {
  Q_OBJECT

 public:
  // approve: false si el codigo no es correcto.
  LinkApproveDialog(const QString& deviceName, std::function<bool(const QString&)> approve,
                    QWidget* parent = nullptr);

 private:
  void tryApprove();

  std::function<bool(const QString&)> approve_;
  QLineEdit* codeEdit_;
  QLabel* errorLabel_;
};

}  // namespace templar::client
