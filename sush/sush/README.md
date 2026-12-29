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
