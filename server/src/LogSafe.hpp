#pragma once

#include <cstdio>
#include <string>

namespace templar::server {

// Cualquier texto que venga de un cliente (usernames, ids, mensajes de
// error que los incluyan) pasa por aqui antes de escribirse en el log. Sin
// esto, un salto de linea dentro de un nombre permitia fabricar lineas
// enteras -- p.ej. un "Login fallido desde <IP>" falso con el que fail2ban
// (ver setup_fail2ban.sh) banearia a un tercero. El recorte evita ademas
// llenar el disco con un "nombre" de varios MB.
inline std::string logSafe(const std::string& text) {
  constexpr size_t kMaxLen = 160;
  std::string out;
  for (unsigned char c : text) {
    if (out.size() >= kMaxLen) {
      out += "...";
      break;
    }
    if (c < 0x20 || c == 0x7f) {
      char hex[5];
      std::snprintf(hex, sizeof(hex), "\\x%02x", c);
      out += hex;
    } else {
      out += static_cast<char>(c);
    }
  }
  return out;
}

}  // namespace templar::server
