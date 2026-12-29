# SUSH

A bash-like shell for Linux, written from scratch in C++17. It requires no external libraries.

## Building and running

```sh
make            # g++ and make are sufficient
./sush
make test       # requires python3 and bash
sudo make install
```

Optionally, copy the example configuration: `cp examples/sushrc ~/.sushrc`

## What does it do?

**Ease of use**
- Syntax highlighting while typing: valid commands appear in green, invalid ones in red
- Suggestions from command history in gray (accept with the → key)
- Tab completion for commands, filenames, and `$variables`
- History navigation via ↑/↓ (based on the prefix typed), search via Ctrl-R, plus `!!` and `!$`
- Multi-line commands and "safe paste" (pasted text is not executed automatically)
- Prompt displays the current directory, Git branch, and the exit code of the last command
- Support for Turkish characters

**Shell language**
- `|`, `&&`, `||`, `;`, `&`, `!`, `( )`, `{ }`
- `>`, `>>`, `<`, `2>&1`, `&>`, `<<EOF`, `<<<`, `<(command)`
- `if`, `for`, `while`, `until`, `case`, functions, `local`, `return`
- `$(...)`, `$((...))`, `((...))`, `[[ ... ]]`, `${x:-y}`, `${x##*/}`, `${x//a/b}`, `${x^^}`
- Standard and associative arrays, `{1..10}`, `*.txt`
- `set -euo pipefail`, `trap`, `getopts`, `read`, `printf`, `mapfile`

**Job control:** Ctrl-C, Ctrl-Z, `jobs`, `fg`, `bg`, `wait`, `kill %1`, `disown`

Type `help` for a list of built-in commands.

## Not yet implemented

`select`, `coproc`, `**` and extglob patterns, `declare -i`, `BASH_SOURCE`, `DEBUG`/`RETURN` traps,
`wait -n`, `read -u`, and bash-completion support. sush is not a direct, drop-in replacement for bash or zsh,
and it has not undergone official POSIX compliance testing.

## Before setting as your login shell

Try using it as `./sush` for a while first. If you wish to set it as your default shell:

```sh
sudo make install
echo /usr/local/bin/sush | sudo tee -a /etc/shells
chsh -s /usr/local/bin/sush
```

To revert: `chsh -s /bin/bash`

## Code structure

| File | Purpose |
|---|---|
| `src/parser.cpp` | Converts the command line into a tree structure |
| `src/expand.cpp` | Expands expressions such as `$variable`, `$(...)`, and `*` |
| `src/arith.cpp` | Arithmetic operations and `[[ ]]` constructs |
| `src/pattern.cpp` | Pattern matching (UTF-8) |
| `src/vars.cpp` | Variable assignments and arrays |
| `src/exec.cpp` | Executes commands, handles pipes and redirection |
| `src/jobs.cpp` | Process groups, signals, and job control |
| `src/builtins.cpp` | Built-in commands |
| `src/editor.cpp` | Line editor and prompt |
| `src/main.cpp` | Entry point |




#TURKISH VERSION

# sush

Linux için C++17 ile sıfırdan yazılmış, bash benzeri bir shell. Harici kütüphane gerektirmez.

## Derleme ve çalıştırma

```sh
make            # g++ ve make yeterli
./sush
make test       # python3 ve bash gerekir
sudo make install
```

İstersen örnek ayarları kopyala: `cp examples/sushrc ~/.sushrc`

## Neler yapıyor?

**Kullanım kolaylığı**
- Yazarken renklendirme: var olan komut yeşil, olmayan kırmızı
- Geçmişten gri renkte öneri (→ tuşu ile kabul)
- Tab ile komut, dosya ve `$değişken` tamamlama
- ↑/↓ ile yazdığın başlangıca göre geçmiş, Ctrl-R ile arama, `!!` ve `!$`
- Çok satırlı komutlar, güvenli yapıştırma (yapıştırılan metin kendiliğinden çalışmaz)
- Prompt'ta klasör, git dalı ve son hata kodu
- Türkçe karakter desteği

**Shell dili**
- `|`, `&&`, `||`, `;`, `&`, `!`, `( )`, `{ }`
- `>`, `>>`, `<`, `2>&1`, `&>`, `<<EOF`, `<<<`, `<(komut)`
- `if`, `for`, `while`, `until`, `case`, fonksiyonlar, `local`, `return`
- `$(...)`, `$((...))`, `((...))`, `[[ ... ]]`, `${x:-y}`, `${x##*/}`, `${x//a/b}`, `${x^^}`
- Normal ve associative array'ler, `{1..10}`, `*.txt`
- `set -euo pipefail`, `trap`, `getopts`, `read`, `printf`, `mapfile`

**Job control:** Ctrl-C, Ctrl-Z, `jobs`, `fg`, `bg`, `wait`, `kill %1`, `disown`

Yerleşik komutların listesi için `help` yaz.

## Henüz olmayanlar

`select`, `coproc`, `**` ve extglob kalıpları, `declare -i`, `BASH_SOURCE`, `DEBUG`/`RETURN` trap'leri,
`wait -n`, `read -u`, bash-completion desteği. sush, bash'in veya zsh'in birebir yerine geçmez
ve resmi bir POSIX uyumluluk testinden geçmemiştir.

## Login shell yapmadan önce

Önce bir süre `./sush` olarak kullan. Varsayılan shell yapmak istersen:

```sh
sudo make install
echo /usr/local/bin/sush | sudo tee -a /etc/shells
chsh -s /usr/local/bin/sush
```

Geri dönmek için: `chsh -s /bin/bash`

## Kod yapısı

| Dosya | Görevi |
|---|---|
| `src/parser.cpp` | Komut satırını ağaca çevirir |
| `src/expand.cpp` | `$değişken`, `$(...)`, `*` gibi ifadeleri açar |
| `src/arith.cpp` | Matematik ve `[[ ]]` |
| `src/pattern.cpp` | Kalıp eşleştirme (UTF-8) |
| `src/vars.cpp` | Atamalar ve array'ler |
| `src/exec.cpp` | Komutları çalıştırır, pipe ve yönlendirme |
| `src/jobs.cpp` | Süreç grupları, sinyaller, job control |
| `src/builtins.cpp` | Yerleşik komutlar |
| `src/editor.cpp` | Satır editörü ve prompt |
| `src/main.cpp` | Giriş noktası |
