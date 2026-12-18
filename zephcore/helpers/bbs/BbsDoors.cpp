/*
 * SPDX-License-Identifier: MIT
 * BbsDoors - Wordle (ES/EN), Hangman (ES/EN), Blackjack, and Trivia.
 */

#include "BbsDoors.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

namespace bbs {

namespace {

/* ASCII 5-letter words, so any keyboard can type them. */
static constexpr const char* kWordleEs[24] = {
	"RADIO", "SOLAR", "MONTE", "FAROS", "CABLE", "TORRE", "CLAVE", "REDES",
	"NODOS", "VALLE", "BRISA", "LUCES", "PINAR", "CARGA", "CAMPO", "SENAL",
	"BOTON", "LIBRO", "FUEGO", "NORTE", "SALTO", "MALLA", "PUNTO", "DATOS",
};

static constexpr const char* kWordleEn[24] = {
	"RADIO", "SOLAR", "NODES", "LINKS", "WAVES", "TOWER", "RELAY", "CRYPT",
	"BYTES", "FRAME", "PULSE", "AUDIO", "CHESS", "BOARD", "SPARK", "RANGE",
	"NORTH", "FIELD", "POWER", "CLOCK", "BADGE", "TRAIL", "ARRAY", "MORSE",
};

static constexpr const char* kHangEs[16] = {
	"ANTENA", "REPETIDOR", "FRECUENCIA", "BATERIA", "MENSAJE", "SATELITE",
	"TELEGRAFO", "MODULACION", "ESPECTRO", "MEMORIA", "MONTANA", "CONSOLA",
	"PAQUETE", "PROTOCOLO", "HORIZONTE", "CIFRADO",
};

static constexpr const char* kHangEn[16] = {
	"ANTENNA", "REPEATER", "FREQUENCY", "BATTERY", "MESSAGE", "SATELLITE",
	"TELEGRAPH", "MODULATION", "SPECTRUM", "GATEWAY", "MOUNTAIN", "TERMINAL",
	"PACKET", "PROTOCOL", "HORIZON", "ENCRYPT",
};

struct TriviaQ {
	const char* q;
	const char* a;
	const char* b;
	const char* c;
	char ans;
};

static constexpr uint8_t TRIVIA_COUNT = 10;
static_assert(TRIVIA_COUNT <= 16, "triv_seen holds one bit per question");

/* A question not asked yet in this session; all asked starts the round again. */
uint8_t pickUnseen(uint16_t& seen, uint32_t rnd)
{
	const uint16_t all = (uint16_t)((1u << TRIVIA_COUNT) - 1u);
	if ((seen & all) == all) {
		seen = 0;
	}
	uint8_t idx = (uint8_t)(rnd % TRIVIA_COUNT);
	while (seen & (1u << idx)) {
		idx = (uint8_t)((idx + 1) % TRIVIA_COUNT);
	}
	seen = (uint16_t)(seen | (1u << idx));
	return idx;
}

static constexpr TriviaQ kTrivEs[TRIVIA_COUNT] = {
	{"Banda ISM LoRa EU?", "433", "868", "915", 'b'},
	{"Modulacion de LoRa?", "CSS", "AM", "PSK", 'a'},
	{"Firma en MeshCore?", "RSA", "Ed25519", "DES", 'b'},
	{"Vel. clasica modem retro?", "2400", "1Gbps", "100M", 'a'},
	{"Que mide el SNR?", "Potencia", "Senal/Ruido", "Voltaje", 'b'},
	{"Puerto UART tipico?", "9600", "50Hz", "220V", 'a'},
	{"Cifrado simetrico MeshCore?", "AES", "MD5", "ROT13", 'a'},
	{"Que significa BBS?", "Bit Bus", "BulletinBoard", "BaseBit", 'b'},
	{"Unidad ganancia antena?", "dBi", "mAh", "kHz", 'a'},
	{"Ano primer IBM PC?", "1975", "1981", "1991", 'b'},
};

static constexpr TriviaQ kTrivEn[TRIVIA_COUNT] = {
	{"EU LoRa ISM band?", "433", "868", "915", 'b'},
	{"LoRa modulation?", "CSS", "AM", "PSK", 'a'},
	{"MeshCore signature?", "RSA", "Ed25519", "DES", 'b'},
	{"Classic retro modem bps?", "2400", "1Gbps", "100M", 'a'},
	{"What does SNR measure?", "Power", "Sig/Noise", "Voltage", 'b'},
	{"Classic serial baud?", "9600", "50Hz", "220V", 'a'},
	{"MeshCore symmetric cipher?", "AES", "MD5", "ROT13", 'a'},
	{"BBS stands for?", "Bit Bus", "BulletinBoard", "BaseBit", 'b'},
	{"Antenna gain unit?", "dBi", "mAh", "kHz", 'a'},
	{"First IBM PC year?", "1975", "1981", "1991", 'b'},
};

uint32_t seedFrom(const uint8_t* pubkey, uint32_t now)
{
	uint32_t h = now ^ 0x9E3779B9u;
	for (size_t i = 0; i < 8; i++) h = (h * 33u) ^ pubkey[i];
	return h ? h : 1u;
}

uint8_t drawCard(uint32_t& rng, uint8_t& aces)
{
	uint8_t r = (uint8_t)((rng % 13) + 1);
	rng = rng * 1664525u + 1013904223u;
	if (r == 1) {
		aces++;
		return 11;
	}
	return r >= 10 ? 10 : r;
}

uint8_t adjustAces(uint8_t total, uint8_t& aces)
{
	while (total > 21 && aces > 0) {
		total -= 10;
		aces--;
	}
	return total;
}

}  // namespace

BbsDoors::BbsDoors()
{
	reset();
}

void BbsDoors::reset()
{
	for (int i = 0; i < MAX_SESSIONS; i++) _slots[i].clear();
}

uint32_t BbsDoors::nextRand(uint32_t& state)
{
	state = state * 1664525u + 1013904223u;
	return state;
}

DoorSession* BbsDoors::getSlot(const uint8_t* pubkey, uint32_t now)
{
	int free_i = -1, lru_i = 0;
	uint32_t lru_t = 0xFFFFFFFFu;
	for (int i = 0; i < MAX_SESSIONS; i++) {
		if (_slots[i].valid) {
			if (memcmp(_slots[i].pubkey, pubkey, PUBKEY_LEN) == 0) {
				_slots[i].last_activity = now;
				return &_slots[i];
			}
			if (_slots[i].last_activity <= lru_t) {
				lru_t = _slots[i].last_activity;
				lru_i = i;
			}
		} else if (free_i < 0) {
			free_i = i;
		}
	}
	int slot = free_i >= 0 ? free_i : lru_i;
	_slots[slot].clear();
	_slots[slot].valid = 1;
	memcpy(_slots[slot].pubkey, pubkey, PUBKEY_LEN);
	_slots[slot].last_activity = now;
	return &_slots[slot];
}

uint16_t BbsDoors::handleWordle(const uint8_t* pubkey, uint8_t lang, uint32_t now,
				const char* arg, char* out, size_t cap)
{
	DoorSession* s = getSlot(pubkey, now);
	if (!s) return 0;

	if (!s->wordle_active || !arg || !arg[0]) {
		uint32_t r = seedFrom(pubkey, now);
		s->wordle_active = 1;
		s->wordle_lang = (lang == LANG_EN) ? LANG_EN : LANG_ES;
		s->wordle_idx = (uint8_t)(nextRand(r) % 24u);
		s->wordle_tries = 0;
		snprintf(out, cap, "%s",
			 s->wordle_lang == LANG_EN
				 ? "Wordle 5L (6 tries). Guess: /wordle RADIO"
				 : "Wordle 5L (6 intentos). Envia: /wordle RADIO");
		return 0;
	}

	char g[8] = {};
	size_t gl = strlen(arg);
	if (gl != 5) {
		snprintf(out, cap, "%s",
			 s->wordle_lang == LANG_EN ? "Need 5 letters (/wordle ABCDE)"
						   : "Necesito 5 letras (/wordle ABCDE)");
		return 0;
	}
	for (size_t i = 0; i < 5; i++) g[i] = (char)toupper((unsigned char)arg[i]);

	const char* target = (s->wordle_lang == LANG_EN) ? kWordleEn[s->wordle_idx]
							 : kWordleEs[s->wordle_idx];
	char fb[16] = {};
	size_t fw = 0;
	bool used[5] = {};
	char mark[5] = {'_', '_', '_', '_', '_'};
	for (int i = 0; i < 5; i++) {
		if (g[i] == target[i]) {
			mark[i] = '=';
			used[i] = true;
		}
	}
	for (int i = 0; i < 5; i++) {
		if (mark[i] == '=') continue;
		for (int j = 0; j < 5; j++) {
			if (!used[j] && g[i] == target[j]) {
				mark[i] = '?';
				used[j] = true;
				break;
			}
		}
	}
	for (int i = 0; i < 5 && fw + 3 < sizeof(fb); i++) {
		if (mark[i] == '=') {
			fb[fw++] = '['; fb[fw++] = g[i]; fb[fw++] = ']';
		} else if (mark[i] == '?') {
			fb[fw++] = '('; fb[fw++] = g[i]; fb[fw++] = ')';
		} else {
			fb[fw++] = '_';
		}
	}
	fb[fw] = '\0';
	s->wordle_tries++;

	if (strcmp(g, target) == 0) {
		s->wordle_active = 0;
		snprintf(out, cap, "%s %s (%u/6) +15pts!",
			 fb, s->wordle_lang == LANG_EN ? "WIN" : "GANAS", (unsigned)s->wordle_tries);
		return 15;
	}
	if (s->wordle_tries >= 6) {
		s->wordle_active = 0;
		snprintf(out, cap, "%s %s: %s",
			 fb, s->wordle_lang == LANG_EN ? "Word" : "Era", target);
		return 0;
	}
	snprintf(out, cap, "Wordle %u/6: %s", (unsigned)s->wordle_tries, fb);
	return 0;
}

uint16_t BbsDoors::handleHangman(const uint8_t* pubkey, uint8_t lang, uint32_t now,
				 const char* arg, char* out, size_t cap)
{
	DoorSession* s = getSlot(pubkey, now);
	if (!s) return 0;

	if (!s->hang_active || !arg || !arg[0]) {
		uint32_t r = seedFrom(pubkey, now ^ 0x5555u);
		s->hang_active = 1;
		s->hang_lang = (lang == LANG_EN) ? LANG_EN : LANG_ES;
		s->hang_idx = (uint8_t)(nextRand(r) % 16u);
		s->hang_lives = 6;
		s->hang_guessed_mask = 0;
	} else {
		char ch = (char)toupper((unsigned char)arg[0]);
		if (ch >= 'A' && ch <= 'Z') {
			uint32_t bit = 1u << (ch - 'A');
			if (!(s->hang_guessed_mask & bit)) {
				s->hang_guessed_mask |= bit;
				const char* w = (s->hang_lang == LANG_EN) ? kHangEn[s->hang_idx]
									  : kHangEs[s->hang_idx];
				if (!strchr(w, ch) && s->hang_lives > 0) {
					s->hang_lives--;
				}
			}
		}
	}

	const char* w = (s->hang_lang == LANG_EN) ? kHangEn[s->hang_idx] : kHangEs[s->hang_idx];
	char mask[24] = {};
	bool complete = true;
	size_t i = 0;
	for (; w[i] && i + 1 < sizeof(mask); i++) {
		char ch = w[i];
		if (ch >= 'A' && ch <= 'Z' && (s->hang_guessed_mask & (1u << (ch - 'A')))) {
			mask[i] = ch;
		} else {
			mask[i] = '_';
			complete = false;
		}
	}
	mask[i] = '\0';

	if (complete) {
		s->hang_active = 0;
		snprintf(out, cap, "%s: %s +10pts!",
			 s->hang_lang == LANG_EN ? "WIN" : "GANAS", w);
		return 10;
	}
	if (s->hang_lives == 0) {
		s->hang_active = 0;
		snprintf(out, cap, "%s: %s",
			 s->hang_lang == LANG_EN ? "GAME OVER" : "FIN", w);
		return 0;
	}
	snprintf(out, cap, "%s (%u) /hangman <L>", mask, (unsigned)s->hang_lives);
	return 0;
}

uint16_t BbsDoors::handleBlackjack(const uint8_t* pubkey, uint8_t lang, uint32_t now,
				   const char* arg, char* out, size_t cap)
{
	DoorSession* s = getSlot(pubkey, now);
	if (!s) return 0;

	if (!s->bj_active || !arg || !arg[0] || strcmp(arg, "new") == 0) {
		s->bj_active = 1;
		s->bj_rng = seedFrom(pubkey, now ^ 0xA5A5u);
		s->bj_p_aces = 0;
		s->bj_d_aces = 0;
		s->bj_p_total = (uint8_t)(drawCard(s->bj_rng, s->bj_p_aces) +
					  drawCard(s->bj_rng, s->bj_p_aces));
		s->bj_p_total = adjustAces(s->bj_p_total, s->bj_p_aces);
		s->bj_d_total = drawCard(s->bj_rng, s->bj_d_aces);
		if (s->bj_p_total == 21) {
			s->bj_active = 0;
			snprintf(out, cap, "BJ 21! +15pts!");
			return 15;
		}
		snprintf(out, cap, "BJ You:%u D:%u+ (/bj hit|stand)",
			 (unsigned)s->bj_p_total, (unsigned)s->bj_d_total);
		return 0;
	}

	if (strcmp(arg, "hit") == 0 || strcmp(arg, "h") == 0) {
		s->bj_p_total = (uint8_t)(s->bj_p_total + drawCard(s->bj_rng, s->bj_p_aces));
		s->bj_p_total = adjustAces(s->bj_p_total, s->bj_p_aces);
		if (s->bj_p_total > 21) {
			s->bj_active = 0;
			snprintf(out, cap, "BJ You:%u %s",
				 (unsigned)s->bj_p_total, lang == LANG_EN ? "BUST" : "PASAS");
			return 0;
		}
		snprintf(out, cap, "BJ You:%u D:%u+ (/bj hit|stand)",
			 (unsigned)s->bj_p_total, (unsigned)s->bj_d_total);
		return 0;
	}

	if (strcmp(arg, "stand") == 0 || strcmp(arg, "s") == 0) {
		while (s->bj_d_total < 17) {
			s->bj_d_total = (uint8_t)(s->bj_d_total + drawCard(s->bj_rng, s->bj_d_aces));
			s->bj_d_total = adjustAces(s->bj_d_total, s->bj_d_aces);
		}
		s->bj_active = 0;
		if (s->bj_d_total > 21 || s->bj_p_total > s->bj_d_total) {
			snprintf(out, cap, "BJ You:%u D:%u %s +10pts!",
				 (unsigned)s->bj_p_total, (unsigned)s->bj_d_total,
				 lang == LANG_EN ? "WIN" : "GANAS");
			return 10;
		}
		if (s->bj_p_total == s->bj_d_total) {
			snprintf(out, cap, "BJ You:%u D:%u PUSH +5pts",
				 (unsigned)s->bj_p_total, (unsigned)s->bj_d_total);
			return 5;
		}
		snprintf(out, cap, "BJ You:%u D:%u %s",
			 (unsigned)s->bj_p_total, (unsigned)s->bj_d_total,
			 lang == LANG_EN ? "LOSE" : "PIERDES");
		return 0;
	}

	snprintf(out, cap, "BJ /bj hit|stand");
	return 0;
}

uint16_t BbsDoors::handleTrivia(const uint8_t* pubkey, uint8_t lang, uint32_t now,
				const char* arg, char* out, size_t cap)
{
	DoorSession* s = getSlot(pubkey, now);
	if (!s) return 0;

	const TriviaQ* bank = (lang == LANG_EN) ? kTrivEn : kTrivEs;
	if (!s->triv_active || !arg || !arg[0]) {
		uint32_t r = seedFrom(pubkey, now ^ 0x3333u);
		s->triv_active = 1;
		s->triv_lang = (lang == LANG_EN) ? LANG_EN : LANG_ES;
		s->triv_idx = pickUnseen(s->triv_seen, nextRand(r));
		const TriviaQ& q = bank[s->triv_idx];
		snprintf(out, cap, "%s a)%s b)%s c)%s (/trivia a|b|c)", q.q, q.a, q.b, q.c);
		return 0;
	}

	char ans = (char)tolower((unsigned char)arg[0]);
	const TriviaQ& q = (s->triv_lang == LANG_EN ? kTrivEn : kTrivEs)[s->triv_idx];
	s->triv_active = 0;
	if (ans == q.ans) {
		s->triv_streak++;
		snprintf(out, cap, "%s +5pts! (racha:%u)",
			 lang == LANG_EN ? "Correct!" : "Correcto!", (unsigned)s->triv_streak);
		return 5;
	}
	s->triv_streak = 0;
	snprintf(out, cap, "%s (%c)", lang == LANG_EN ? "Wrong" : "Fallo", q.ans);
	return 0;
}

}  // namespace bbs
