#!/usr/bin/env bash
export LC_ALL=C.UTF-8
SUSH=$(realpath "${1:-./sush}")
pass=0 fail=0
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

check() {
    local script=$1 want got ws gs
    rm -rf "$work/d"; mkdir -p "$work/d"
    want=$(cd "$work/d" && timeout 10 bash --norc -c "$script" 2>/dev/null </dev/null); ws=$?
    rm -rf "$work/d"; mkdir -p "$work/d"
    got=$(cd "$work/d" && timeout 10 "$SUSH" -c "$script" 2>/dev/null </dev/null); gs=$?
    if [[ $want == "$got" && $ws == "$gs" ]]; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        printf 'FAIL: %s\n  bash(%s): %q\n  sush (%s): %q\n' "$script" "$ws" "$want" "$gs" "$got"
    fi
}

check 'echo hello   world'
check "echo 'a  b' \"c  d\" e\\ \\ f"
check 'echo "a\"b" '\''$x'\'' "\$y" "a\qb"'
check "echo \$'a\\tb\\n'"
check 'echo ab\
cd'
check 'echo a # comment
echo b#notcomment'
check 'x="a   b"; echo $x; echo "$x"'
check 'echo ${u:-def} ${u-d2}; e=; echo "[${e:-a}][${e-b}]"'
check 'echo ${v:=set}; echo $v'
check 'x=1; echo ${x:+yes} "[${n:+no}]"'
check 'f=/a/b/c.tar.gz; echo ${f##*/} ${f#*/} ${f%.*} ${f%%.*} ${#f}'
check 'f=aXbXc; echo ${f/X/-} ${f//X/-} ${f:1} ${f:1:2} ${f: -2}'
check '(echo ${x:?boom}) || echo failed'
check 'set -- a "b c" d; echo $#; for i in "$@"; do echo "<$i>"; done; for i in $*; do echo "($i)"; done'
check 'set --; for i in "$@"; do echo X; done; printf "[%s]\n" a "$@" b'
check 'set -- a b c; IFS=,; echo "$*"'
check 'set -- 1 2 3; shift; echo $1 $#'
check 'IFS=:; x=a::b:; for i in $x; do echo "<$i>"; done'
check 'x=" a b "; printf "<%s>" $x "$x"; echo'
check 'printf "<%s>" "" $empty "$empty"; echo'
check 'x=a; x+=b; echo $x'
check 'n=HOME; HOME=/h; echo ${!n} ~ ~/x "~" a~'
check 'x=abc; y=x; echo ${#x} ${y}'
check 'echo $(echo a b)  "$(printf "1\n2\n")" `echo back`'
check 'echo "$(echo ")")" $(case a in a) echo yes;; esac)'
check 'x=$(false); echo $?'
check 'echo $((1+2*3)) $(( (1+2)*3 )) $((7/2)) $((7%3)) $((2**10))'
check 'x=5; echo $((x++)) $x $((++x)) $((x+=10)) $x'
check 'echo $((1<<4|3)) $((5>3 ? 10 : 20)) $((0x1F)) $((010)) $((-5/2)) $((!0 && 1))'
check 'y=0; echo $((0 && (y=5))) $y'
check '((3>2)) && echo yes; i=0; ((i++)); echo $? $i'
check 'echo $((1/0)); echo after'
check 'touch a.c b.c .h; echo *.c; echo "*.c" \*.c; echo *.zz; echo .*h'
check 'echo {a,b}{1,2} x{1..4}y {c..a} pre{,post} {a} "{a,b}"'
check 'echo [ ] a[1]'
check 'echo hi | tr a-z A-Z | rev'
check 'false | true; echo $?; set -o pipefail; false | true; echo $?'
check '! true; echo $?; ! false; echo $?'
check 'echo one > f; echo two >> f; cat < f; wc -l < f'
check 'ls nope 2>/dev/null; echo $?; { echo o; echo e >&2; } 2>&1 | sort'
check '{ echo a; echo b >&2; } &> both; cat both'
check 'exec 3> t; echo via3 >&3; exec 3>&-; cat t'
check 'x=world; cat <<EOF
hello $x $((1+1)) "q"
EOF
cat <<'\''EOF'\''
raw $x
EOF'
check 'cat <<-END
	tabbed
	END
echo ok'
check 'cat <<A; cat <<B
1
A
2
B'
check 'tr a-z A-Z <<< "here string"'
check 'printf "%s\n" 1 2 3 | while read n; do echo "n=$n"; done'
check 'echo "a b c d" | { read x y rest; echo "$y/$rest"; }'
check 'echo "k=v=w" | { IFS== read a b; echo "$a|$b"; }'
check 'cat <(echo proc) <(echo sub)'
check 'yes | head -n 2'
check 'if false; then echo a; elif true; then echo b; else echo c; fi'
check 'i=0; while [ $i -lt 3 ]; do echo $i; i=$((i+1)); done'
check 'i=3; until ((i==0)); do echo $i; ((i--)); done'
check 'for i in 1 2 3; do [ $i = 2 ] && continue; echo $i; done'
check 'for i in 1 2; do for j in a b; do [ $j = b ] && break 2; echo $i$j; done; done; echo end'
check 'for ((i=0;i<3;i++)); do echo -n $i; done; echo'
check 'for x in abc a1 zzz "*"; do case $x in a[0-9]) echo digit;; a*|b) echo a;; "*") echo star;; *) echo other;; esac; done'
check 'case a in a) echo 1 ;& b) echo 2;; c) echo 3;; esac'
check '(x=1; echo $x); echo "[$x]"; { y=2; }; echo $y'
check 'true && echo y || echo n; false && echo y || echo n'
check 'f() { echo "$1-$#"; return 3; }; f a b; echo $?'
check 'function g { local x=in; echo $x; }; x=out; g; echo $x'
check 'fact() { if (($1<=1)); then echo 1; else echo $(( $1 * $(fact $(($1-1))) )); fi; }; fact 5'
check 'f() { for a; do echo $a; done; }; f p q'
check 'X=tmp env | grep "^X="; echo "[$X]"'
check 'f() { echo $V; }; V=1; V=2 f; echo $V'
check '[ -d . ] && [ ! -f nope ] && test 3 -gt 2 -a a = a && echo ok'
check 'x="a b"; [[ $x == a* && -n $x ]] && echo m; [[ $x == "a*" ]] || echo lit'
check '[[ abc123 =~ ^[a-z]+([0-9]+)$ ]] && echo re; [[ 2 -lt 10 && ! b < a ]] && echo cmp'
check '[ "" ] || echo empty; [ ! ] && echo bang'
check 'printf "%05d|%-4s|%x %.2f %%\n" 42 ab 255 3.14159; printf "%d\n" 1 2'
check 'printf "%q\n" abc; echo -e "a\tb"; echo -n x; echo y'
check 'export A=1; sh -c "echo \$A"; unset A; echo "[$A]"'
check 'readonly R=1; R=2; echo $R'
check 'cd /usr; pwd; cd lib; echo $PWD; cd - >/dev/null; pwd'
check 'shopt -s expand_aliases
alias hi="echo hello "
hi there'
check 'eval "z=9; echo \$z"'
check 'echo "v=1; echo src \$1" > s; . ./s arg; echo $v'
check 'type cd | head -1; command -v sh >/dev/null && echo found'
check 'set -- -a -b val rest; while getopts ab: o; do echo "$o:$OPTARG"; done; echo $OPTIND'
check 'trap "echo bye" EXIT; echo hi'
check 'trap "echo got" USR1; kill -USR1 $$; echo next'
check 'set -e; false; echo no'
check 'set -e; false || true; if false; then :; fi; echo yes'
check '(set -u; echo $nothing; echo no) || echo failed'
check 'exit 7'
check 'sleep 0.1 & wait $!; echo $?; (exit 4) & wait $!; echo $?'
check 'sleep 0.2 & echo first; wait; echo done'
check 'nosuchcmd; echo $?'
check 'echo )'
check 'if true; then echo x'
check 'echo "unterminated'
printf '#!/bin/sh\necho x\n' >/dev/null
check 'printf "echo noshebang \$1\n" > s; chmod +x s; ./s ok'

check 'echo "$(echo "$(echo "a  b")")"'
check 'x=$(cat <<EOF
in subst )
EOF
); echo "$x"'
check 'a=1 b=$((a+1)) c="$a $b"; echo "$c"'
check 'set -e; f() { false; echo inside; }; f || true; echo ok'
check 'set -e; x=$(false) || echo caught; (false); echo no'
check 'for i in 1 2 3; do echo $i; done | while read l; do echo "[$l]"; break; done'
check 'f() { return 2; }; if f; then :; else echo $?; fi'
check 'x="*"; echo "$x"; y="a  *"; printf "<%s>" "$y"; echo'
check 'IFS=" ,"; x="a , b,,c"; for i in $x; do echo "<$i>"; done'
check 'a="hello world"; echo "${a// /_}" "${a/o*/X}" "${a#"hel"}"'
check 'n=0; while :; do n=$((n+1)); case $n in 3) continue;; 6) break;; esac; printf %s $n; done; echo'
check 'seq 100000 | head -n1; seq 100000 | wc -l'
check 'x=$(seq 20000); echo ${#x}'
check 'cat <<EOF | sort
b
a
EOF'
check 'if true
then
  echo multi
fi &&
echo chained |
cat'
check 'f() { echo in; } ; f > o; cat o; type f | head -1'
check 'g() { local a=1; h; echo $a; }; h() { a=2; }; a=0; g; echo $a'
check 'printf "%s\n" "$((1,2,3))" $((-9223372036854775807-1))'
check 'while read -r a; do echo "$a"; done <<EOF
x\ty
z
EOF'
check 'echo {1..3}{a..b}; v="{a,b}"; echo $v'
check 'x=1; f() { local x=2; (echo $x); }; f; echo $x'

check 'x="a  b"; export y=$x; echo "$y"; f() { local z=$1 w="$2"; echo "[$z|$w]"; }; f "p q" "r s"'
check 'set -- a "b c" d e; printf "<%s>" "${@:2}"; echo; printf "<%s>" "${@:2:2}"; echo; echo ${*: -1}'
check 's=şğüıöç; echo ${#s} ${s:1:2} ${s: -2} ${s#?} ${s%??}'
check 'export P=~/x; echo $P | grep -c "^/"'
check 'time true; echo $?'
check 'alias ls="ls -a"; ls / >/dev/null; echo $?'
check 'for i in 1 2 3; do cat <(echo $i); done'
check 'printf "%s\n" a b c > f; while read -r l; do echo "- $l"; done < f'
check 'a="$(printf "x y")"; set -- $a "$a"; echo $#'
check 'echo } done fi; echo {} \; stash@{0}'

check 's=çay; echo ${s#??} ${s%?} "${s//?/.}" ${s//[çy]/_}; case $s in ???) echo three;; esac; [[ $s == ?a? ]] && echo ok'
check 'x=a.b.c; echo ${x//./ } ${x/#a/Z}; y="a1b22"; echo ${y//[0-9]/} ${y//[[:alpha:]]/-}'
check 'case "[" in [) echo br;; esac; case b in [!a]) echo not-a;; esac; case - in [a-]) echo dash;; esac'

check 'a=(one "two words" three); echo ${a[0]} "${a[1]}" ${#a[@]} ${#a[1]} $a; for x in "${a[@]}"; do echo "<$x>"; done'
check 'a=(1 2 3); a+=(4); a[10]=x; echo "${a[*]}" "${!a[@]}" ${a[-1]}; unset "a[1]"; echo ${a[@]} ${#a[*]}'
check 'a=(x y z w); echo ${a[@]:1:2} "${a[@]/#/-}" ${a[@]^^}; b=("${a[@]}" end); echo ${#b[@]}'
check 'declare -A m; m[a]=1; m["b c"]=2; echo ${m[a]} "${m[b c]}" ${#m[@]}; m+=([d]=4); echo ${m[d]}; for k in "${!m[@]}"; do echo "$k"; done | sort'
check 'declare -A m=([x]=10 [y]=20); echo $((m[x]+m[y])); [[ -v m[x] ]] && echo has'
check 'a=(5 6 7); i=1; echo ${a[i]} ${a[i+1]} $((a[0]*a[i])); ((a[2]++)); echo ${a[2]}'
check 'f() { local a=(l1 l2); echo ${a[@]}; }; a=(g); f; echo ${a[@]}'
check 'a=(
  one   # comment
  two
); echo ${a[@]}'
check 'a=($(echo p q r)); echo ${#a[@]}; a=(); echo ${#a[@]} "${a[@]}" end'
check 'printf "x\ny z\n" > f; mapfile -t l < f; echo ${#l[@]} "${l[1]}"'
check 'read -ra p <<< "u v w"; echo ${p[2]} ${#p[@]}'
check 'false | true | false; echo ${PIPESTATUS[@]}'
check '[[ v12.5 =~ ([0-9]+)\.([0-9]+) ]] && echo ${BASH_REMATCH[1]}-${BASH_REMATCH[2]}'
check 'x=HeLLo; echo ${x^^} ${x,,} ${x^}'
check 'set -- a b c; echo "${@/#/+}" ${*^^}'

check 'echo hi > f; x=$(<f); echo "$x" $(< f)'
check 'echo {01..10} {1..10..3} {10..1..4} {a..e..2} {005..7}'
check 'echo $((10#009 + 16#ff + 2#101 + 36#Z))'
check 'set -Eeuo pipefail; false | true; echo no'
check 'shopt -s nullglob; a=(*.none); echo ${#a[@]}; shopt -u nullglob; echo *.none'
check 'shopt -s dotglob; touch .h v; echo *'
check 'trap "echo ERR-caught" ERR; false; true; if false; then :; fi; false || true; echo end'
check 'echo $LINENO
echo $LINENO

echo $LINENO'
check '[ $EUID -eq $(id -u) ] && [ $UID -eq $(id -ru) ] && echo uid; [ -n "$HOSTNAME" ] && echo host; echo ${OSTYPE%%-*}'
check 'true a b last; echo $_; mkdir -p zz && cd $_ && basename $PWD'
check 'echo abc | { read -t 2 x; echo $x; }'
check 'case ab in a*) echo 1;;& *b) echo 2;;& x) echo 3;; *) echo 4;; esac'
check 'ls() { command ls "$@"; }; touch q; ls q'

got=$(printf 'read x\nhello\necho "got $x"\nfor i in 1 2\ndo echo $i\ndone\n' | "$SUSH")
if [[ $got == $'got hello\n1\n2' ]]; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL: stdin script: $got"; fi

echo "passed: $pass  failed: $fail"
[[ $fail == 0 ]]
