/* Check single-character math descriptions without an output module.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "../server/symbols.c"

struct SpeechdOptions SpeechdOptions;

void MSG(int level, const char *format, ...)
{
}

void MSG2(int level, const char *kind, const char *format, ...)
{
}

static void check(const char *input, SPDMessageType type, SymLvl level,
		  char *language, const char *expected, SPDMessageType result)
{
	TSpeechDMessage msg = { 0 };

	msg.settings.type = type;
	msg.settings.symbols_preprocessing = level;
	msg.settings.msg_settings.voice.language = language;
	msg.settings.msg_settings.punctuation_mode = SPD_PUNCT_NONE;
	msg.buf = g_strdup(input);
	g_assert_true(insert_symbols(&msg, 0));
	g_assert_cmpstr(msg.buf, ==, expected);
	g_assert_cmpint(msg.settings.type, ==, result);
	g_free(msg.buf);
}

int main(void)
{
	SpeechdOptions.user_conf_dir = ".";
	symbols_preprocessing_add_file("symbols.dic");
	symbols_preprocessing_add_file("combining.dic");

	/* U+0331 composes with b. The mark must be found first. */
	check("b\u0331", SPD_MSGTYPE_CHAR, SYMLVL_CHAR, "en-US",
	      "b with underline", SPD_MSGTYPE_TEXT);
	check("+\u0338", SPD_MSGTYPE_CHAR, SYMLVL_CHAR, "en",
	      "plus with slash", SPD_MSGTYPE_TEXT);
	check("x\u20d2", SPD_MSGTYPE_CHAR, SYMLVL_CHAR, "en",
	      "x with vertical line", SPD_MSGTYPE_TEXT);

	/* Other input still undergoes ordinary Unicode normalization. */
	check("b\u0331", SPD_MSGTYPE_TEXT, SYMLVL_CHAR, "en",
	      "\u1e07", SPD_MSGTYPE_TEXT);
	check("e\u0301", SPD_MSGTYPE_CHAR, SYMLVL_CHAR, "en",
	      "\u00e9", SPD_MSGTYPE_CHAR);
	check("b\u0331", SPD_MSGTYPE_CHAR, SYMLVL_ALL, "en",
	      "\u1e07", SPD_MSGTYPE_CHAR);
	check("b\u0331", SPD_MSGTYPE_CHAR, SYMLVL_CHAR, "zz",
	      "\u1e07", SPD_MSGTYPE_CHAR);

	symbols_preprocessing_clear_files();
	symbols_preprocessing_add_file("symbols.dic");
	check("b\u0331", SPD_MSGTYPE_CHAR, SYMLVL_CHAR, "en",
	      "\u1e07", SPD_MSGTYPE_CHAR);
	symbols_preprocessing_add_file("combining.dic");
	check("b\u0331", SPD_MSGTYPE_CHAR, SYMLVL_CHAR, "en",
	      "b with underline", SPD_MSGTYPE_TEXT);
	symbols_preprocessing_clear_files();
	return 0;
}
