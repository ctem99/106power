# /var/root/.profile of the Leopard disk for qemu powernv8 (src/p36-leopard/disk.sh), read by the login shell after
# /etc/profile. In single user, while no key reaches the shell, it runs what the boot-args ask for: each word do=<command>,
# with "+" for a blank, in turn, e.g. "do=mount+-uw+/ do=ls+/Users". Each is printed with its answer and its exit status;
# then the shell is left to its prompt. A system started without -s does not see any of it. The firmware's prompt takes a line
# of 80 characters, "setenv boot-args " among them: what is beyond is lost without a word.
args=" $(/usr/sbin/sysctl -n kern.bootargs) "
case $args in
*" -s "*)
  set -f
  number=0
  echo "== start"
  for arg in $args; do
    case $arg in do=*) ;; *) continue ;; esac
    number=$((number + 1))
    command=$(echo "${arg#do=}" | /usr/bin/tr + ' ')
    echo "== run $number: $command"
    set +f
    eval "$command"
    echo "== end $number: status $?"
    set -f
  done
  echo "== done: $number commands"
  set +f
  unset number command arg
  ;;
esac
unset args
