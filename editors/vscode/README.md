# Skep for Visual Studio Code

Colours for `.skep` files: comments, strings, symbols, numbers, keyword
messages, primitives (`_Name:`), `:=`, `^`, `<-`, the `(| |)` of an object
with slots, parent slots (`name*`), and `= ? '...'` declarations. Brackets
match and close, and the comment command wraps in `"..."`.

There is nothing to build. To install, link this folder into the
extensions folder of VS Code and restart it:

```
ln -s "$PWD/editors/vscode" ~/.vscode/extensions/germanviscuso.skep-0.1.0
```

or copy it there under that name. `.skep` files then open as Skep. To
remove it, delete the link.

The grammar names what each piece of text is; the colour theme decides
which of those names get a colour. A theme with many colours, such as
"Dark Modern" or "Dark+", gives one to nearly everything here. The plain
"Dark (Visual Studio)" and "Light (Visual Studio)" themes colour few
names, so keyword messages, primitives and symbols each carry a second
name that those themes do colour.

To see what the grammar makes of a piece of text, put the cursor on it and
run "Developer: Inspect Editor Tokens and Scopes".
