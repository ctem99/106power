# /var/root/.profile of the second memory-disk root (src/p6-root/mkroot.sh --commands), read by the login shell after
# /etc/profile: runs each line of /var/root/commands and prints it with its answer and its exit status, then leaves the
# shell to its prompt. After each part of at most $rows lines it waits, so that a reader of the screen sees all of it;
# "| page" cuts a long answer into such parts. No line it prints looks like the shell's prompt.
rows=30
page() {
  local n=0 line
  while IFS= read -r line; do
    printf '%s\n' "$line"
    n=$((n + 1))
    [ $((n % rows)) -ne 0 ] || { echo "== more"; /bin/sleep 5; }
  done
}
echo "== start"
/bin/sleep 5
number=0
while IFS= read -r command <&3; do
  number=$((number + 1))
  echo "== run $number: $command"
  eval "$command" 3<&-
  echo "== end $number: status $?"
  /bin/sleep 5
done 3< /var/root/commands
echo "== done: $number commands"
unset rows number command
unset -f page
