# Board viewer

Open it at <https://leviothon2.github.io/PaperMP3/boards/>. It shows every board as it will look when made, and each Gerber layer on its own.

GitHub rebuilds the page from the zips in [Gerber_files](../Gerber_files/) whenever they change on `main`. To build it yourself with Node.js 20 or newer:

```
npm ci
npm run build       # writes site/index.html, which opens in any browser
npm run previews    # also updates the pictures in ../Board_images
```

To add a board, put its zip in `Gerber_files` and add a line to `boards` in `build.mjs`.
