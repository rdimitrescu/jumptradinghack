#!/bin/bash
# µblame demos:
#   ./demo_agent.sh   the agent loop: µblame finds the problem, the agent applies the fix,
#                     µblame checks it, before/after verdict (~2 min, needs root)
#   ./demo_tui.sh     the live TUI on io-intensive: watch the latency of 10,000 messages
#                     build up (~6 s; --replay for no root)
cd "$(dirname "$0")" || exit 1
printf "\n  1) agent loop   (find → fix → verify)\n  2) live TUI     (io-intensive)\n\n  choose 1 or 2: "
read -r c </dev/tty || exit 0
case $c in
1) exec ./demo_agent.sh "$@" ;;
2) exec ./demo_tui.sh "$@" ;;
*) echo "nothing chosen" ;;
esac
