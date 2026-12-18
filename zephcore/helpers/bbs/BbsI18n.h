/*
 * SPDX-License-Identifier: MIT
 * BbsI18n - bilingual ES/EN concise strings for 150-byte LoRa BBS replies.
 *
 * Host-tested, zero Zephyr dependencies.
 */

#pragma once

#include "BbsConfig.h"

namespace bbs {

enum StrId : uint8_t {
	STR_MENU_HDR = 0,
	STR_MENU_L1,
	STR_MENU_L2,
	STR_MENU_L3,
	STR_HELP_1,
	STR_HELP_2,
	STR_BANNED,
	STR_RATE_LIMIT,
	STR_READ_ONLY,
	STR_PRIVATE_LOCK,
	STR_PASS_OK,
	STR_PASS_BAD,
	STR_BAD_CMD,
	STR_EMPTY,
	STR_POST_OK,
	STR_POST_ERR,
	STR_MAIL_SENT,
	STR_MAIL_NOT_FOUND,
	STR_MAIL_DEL_OK,
	STR_USER_NOT_FOUND,
	STR_WALL_OK,
	STR_POLL_VOTED,
	STR_POLL_DUP,
	STR_POLL_ERR,
	STR_NICK_OK,
	STR_NICK_BAD,
	STR_BIO_OK,
	STR_LANG_OK,
	STR_NOTIFY_ON,
	STR_NOTIFY_OFF,
	STR_GAMES_MSG,
	STR_FEEDS_MSG,
	STR_SYSOP_ONLY,
	STR_SYSOP_OK,
	STR_MAIL_FULL,
	STR_MAIL_QUOTA,
	STR_POLL_FULL,
	STR_STORE_ERR,
	STR_ROOM_OFF,
	STR_ROOM_AUTH,
	STR_ROOM_RO,
	STR_ROOM_POST_OK,
	STR_ROOM_EMPTY,
	STR_ROOMS_EMPTY,
	STR_COUNT
};

inline const char* tr(uint8_t lang, StrId id)
{
	static constexpr const char* const kEs[STR_COUNT] = {
		"[ZephBBS] Mail:%u Turn:%u",
		"1.Tablones 2.Mail 3.Nodo",
		"4.Muro/Enc 5.Juegos 6.Info",
		"7.Feeds 0.Who/Lang (?=ayuda)",
		"Atajos: /boards /read B /post B T /mail /send @u T /room /say",
		"/rooms /node /wall /polls /info /who /wordle /hangman /bj /trivia /hof /lang",
		"Acceso denegado: usuario baneado.",
		"Espera un poco (limite de envio).",
		"BBS solo lectura. Usa /pass <clave> si tienes acceso.",
		"BBS privada. Envia: /pass <clave>",
		"Acceso concedido!",
		"Clave incorrecta.",
		"Comando invalido. Envia ? o /menu.",
		"Sin elementos.",
		"Publicado (#%u).",
		"Error al publicar (tablero lleno o invalido).",
		"Correo enviado a %s.",
		"Mensaje no encontrado.",
		"Correo #%u borrado.",
		"Usuario no encontrado (@nick o hex).",
		"Escrito en el muro.",
		"Voto registrado.",
		"Ya has votado o encuesta cerrada.",
		"Encuesta u opcion invalida.",
		"Nick cambiado a %s.",
		"Nick invalido (1-16 chars, sin espacios).",
		"Bio actualizada.",
		"Idioma: Espanol (es).",
		"Avisos directos: ON.",
		"Avisos directos: OFF.",
		"Juegos: /wordle /hangman /bj /trivia /hof | Ajedrez/Damas [App]",
		"Este nodo no tiene feeds WiFi.",
		"Solo SysOp.",
		"SysOp OK.",
		"Buzones llenos de correo sin leer; prueba mas tarde.",
		"Tienes demasiados correos sin leer pendientes.",
		"Encuesta completa: no admite mas votos.",
		"No se pudo guardar el cambio.",
		"Sala local desactivada.",
		"Sala privada. Envia: /room pass <clave>",
		"Sala solo lectura. Usa /room pass <clave> si tienes permiso.",
		"Publicado en la sala.",
		"Sala vacia.",
		"Sin salas conocidas aun.",
	};

	static constexpr const char* const kEn[STR_COUNT] = {
		"[ZephBBS] Mail:%u Turn:%u",
		"1.Boards 2.Mail 3.Node",
		"4.Wall/Polls 5.Games 6.Info",
		"7.Feeds 0.Who/Lang (?=help)",
		"Cmds: /boards /read B /post B T /mail /send @u T /room /say",
		"/rooms /node /wall /polls /info /who /wordle /hangman /bj /trivia /hof /lang",
		"Access denied: banned user.",
		"Slow down (rate limit).",
		"Read-only BBS. Use /pass <key> if allowed.",
		"Private BBS. Send: /pass <key>",
		"Access granted!",
		"Invalid password.",
		"Invalid command. Send ? or /menu.",
		"Nothing here yet.",
		"Posted (#%u).",
		"Post failed (invalid board or full).",
		"Mail sent to %s.",
		"Mail not found.",
		"Mail #%u deleted.",
		"User not found (@nick or hex).",
		"Posted to wall.",
		"Vote recorded.",
		"Already voted or poll closed.",
		"Invalid poll or option.",
		"Nick set to %s.",
		"Invalid nick (1-16 chars, no spaces).",
		"Bio updated.",
		"Language: English (en).",
		"Direct alerts: ON.",
		"Direct alerts: OFF.",
		"Games: /wordle /hangman /bj /trivia /hof | Chess/Checkers [App]",
		"This node has no WiFi feeds.",
		"SysOp only.",
		"SysOp OK.",
		"Mail store full of unread mail; try later.",
		"Too many of your mails are still unread.",
		"Poll is full: no more votes.",
		"Could not save the change.",
		"Local room is off.",
		"Private room. Send: /room pass <key>",
		"Read-only room. Use /room pass <key> if allowed.",
		"Posted to room.",
		"Room is empty.",
		"No known rooms yet.",
	};

	const size_t idx = (size_t)id;
	if (idx >= STR_COUNT) {
		return "";
	}
	return (lang == LANG_EN) ? kEn[idx] : kEs[idx];
}

}  // namespace bbs
