/*
 * Lab code for measurements, never part of the game: fork/tools/underground_lab.py adds it, in place of console.inc,
 * to console_cmds.cpp of a tree without the underground, the unmodified game. It has 'lab queries' alone.
 */
#include <cstdio>

void LabSurfaceQueries(std::FILE *out, int scale);

/** 'lab queries <file> <scale>'. @copydoc IConsoleCmdProc */
static bool ConLab(std::span<std::string_view> argv)
{
	if (argv.size() != 4 || argv[1] != "queries") return false;
	std::FILE *out = std::fopen(std::string(argv[2]).c_str(), "w");
	if (out == nullptr) return false;
	LabSurfaceQueries(out, static_cast<int>(ParseInteger(argv[3]).value_or(0)));
	std::fclose(out);
	IConsolePrint(CC_DEFAULT, "lab: queries done");
	return true;
}
