# For whoever works on this, person or AI

**First rule: the mod must keep working when something we do not control goes away** (other mods, web pages, download servers, Steam). No parts
of other projects, nothing fetched during the setup, never "the newest version" of anything. All of it: [docs/PRINCIPLES.md](docs/PRINCIPLES.md).

- No files taken from the games themselves (pictures, sounds, data) in this repository or in a release. The button pictures in `assets/glyphs` are our own drawings and do ship; `tools/make-glyphs.sh` puts them into the mod. No code copied from projects whose licence does not allow it.
- Nothing about the people behind it: no names, paths or profile names.
- Test commands exist only in test builds (`sh build.sh test`); `tools/package.sh` refuses a release that has them.
- Say in the changelog what has not been tried.
