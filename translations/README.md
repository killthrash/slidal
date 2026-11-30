# Translating Slidal

Slidal's translations live in `<language>/LC_MESSAGES/slidal.po` under this folder. The [Polish catalog](pl/LC_MESSAGES/slidal.po) is a working example.

## Edit a translation

Edit the `msgstr` entries and leave the English `msgid` entries as they are. For strings with plurals, fill in each `msgstr[n]` according to the language's plural rules. Keep placeholders such as `{}`, `{0}`, and `{n}` intact so Slidal can fill them in.

## Add a language

Use the Polish catalog as a starting point. Put the new `slidal.po` in its own language folder, update the `Language` and `Plural-Forms` headers, and clear the Polish translations before adding yours. Add the language to [the language list](../src/core/settings/languages.h) so it appears in Settings. Rebuild Slidal to bundle the catalog.

## Ground rules

- AI is fine for a first draft. Review every line it gives you before opening a PR. Rewrite anything that sounds stiff, gets the meaning wrong, or looks out of place in the app.
- Use the same terms for the same things across screens. Keep buttons and menu labels short enough to read at a glance.
- For missing data, use your language’s usual short equivalent of “N/A” if it fits. A plain hyphen (`-`) is fine.
- Try the translation in Slidal. Pick your language under **App language** in Settings and check the screens you changed for awkward wording, clipped labels, and numbers that read wrong.
