# How to import symbols dictionaries

* Download NVDA sources using this link: https://github.com/nvaccess/nvda/archive/beta.zip
* Extract the archive in the locale/symbolsrc sub-directory of your Speech-Dispatcher repository, which will create a nvda-beta folder
* Download the latest unicode CLDR release by clicking the `"cldr-common-<version>.zip"` link on this web page: https://unicode.org/Public/cldr/latest
* Extract the downloaded file into a sub-directory of locale/symbolsrc named cldr
* Download UnicodeData.txt: https://www.unicode.org/Public/UCD/latest/ucd/UnicodeData.txt and put it into the locale/symbolsrc directory
* In locale, type:
```
make import-symbols
```
* When some dictionaries are added, add them to the variable nobase_localedata_DATA in the file Makefile.am located in the "locale" directory.
Use the following syntax to list the new file : `lang/file.dic \` with a tab character before.
Please keep the alphabetical order.

## Dictionaries previously imported from Orca

The `orca.dic`, `orca-chars.dic`, and `orca-math.dic` dictionaries are
retained with their existing translations. They are no longer regenerated
by `make import-symbols`: Orca has removed the character and mathematical
symbol tables that were used by the import script. Installing Orca is
therefore no longer required to import dictionaries.

After importing NVDA dictionaries, `make import-symbols` runs
`update-orca-symbols.py` to remove symbols from the Orca dictionaries
when the same symbol is present in the same locale's `symbols.dic`.
This compares symbol identifiers, including escaped identifiers, rather than
translations or punctuation levels. The remaining lines are preserved unchanged.
Complex-symbol patterns are not used for this comparison.

Dictionaries with no remaining symbols are deleted. The script reports each
deleted file: manually remove its entry from `nobase_localedata_DATA` in
`Makefile.am`. The script does not modify `Makefile.am`.

## Combining math marks

With `SymbolsPreproc "char"` and `SymbolsPreprocFile "combining.dic"`, Speech
Dispatcher checks for a combining mark before Unicode normalization can
merge it with the preceding character.
For example, the two code points U+0062 U+0331 can be read as “b with
underline”. Ordinary text uses the usual normalization.

To localize a description, add a `combining.dic` for your language and
list it in `Makefile.am`. Copy the mark from `en/combining.dic` and
separate it from its description with a tab. Place `%s` where the spoken
name of the base character belongs. If a language has no matching entry,
Speech Dispatcher keeps the usual reading.
