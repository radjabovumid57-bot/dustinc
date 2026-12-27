printf '#!/bin/sh\nexec clang -fsanitize=address,undefined -g "$@"\n' > /tmp/dust_asan_cc; chmod +x /tmp/dust_asan_cc
cd zz_adv
for f in *.dust; do
  [ $f = mod.dust ] && continue
  if DUSTINC_CC=/tmp/dust_asan_cc ../build/dustinc build $f -o /tmp/dust_adv >/tmp/dust_adv.log 2>&1; then
    printf '%-24s %s\n' $f "$(ASAN_OPTIONS=detect_leaks=1 /tmp/dust_adv 2>&1 | grep -oE 'ERROR: [A-Za-z]*Sanitizer: [a-zA-Z -]*|runtime error.*|^panic.*' | head -1)"
  else printf '%-24s refused: %s\n' $f "$(grep -m1 error /tmp/dust_adv.log | sed 's/.*error: //')"; fi
done
