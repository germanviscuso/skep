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

To see what the grammar makes of a piece of text, put the cursor on it and
run "Developer: Inspect Editor Tokens and Scopes".
