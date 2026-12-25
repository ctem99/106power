# awk -f registers.awk <log of atomrun> [<log of driverrun>]: each register with how often it is read and written, in
# asic_init and in the rest (the display engine's clock and the mode set for the VGA output), and the tables that use it.
# "waits" counts the reads that answers.tsv answers. The DP columns count the same of the ROM's tables in driverrun's log from
# the display's start on: the monitor found, a mode set for the DisplayPort output, the display off; its "DP answers" are the
# reads that the card or the monitor has to answer.
# 0x0004[0x2B88], a register reached through the index 0x0000 and the data register 0x0004, counts as 0x2B88 and for 0x0004;
# 0x2A48[0x009F] and 0x0034[...] stay as they are, for what they name has no address of its own.
BEGIN {
  FS = OFS = "\t"
  print "# register", "init reads", "init writes", "mode reads", "mode writes", "waits", "tables",
    "DP reads", "DP writes", "DP answers", "DP tables"
}
FNR == 1 { run++ }
run == 1 && /^note\tasic_init ended/ { phase = 1 }
run == 2 && /^note\tstep / { phase = $2 == "step dce" || phase == 2 ? 2 : 3 }
($1 == "read" || $1 == "answer" || $1 == "write") && (run == 1 || phase == 2 && $2 != "driver") {
  r = $4
  if (r ~ /^0x0004\[/) { count("0x0004"); r = substr(r, 8, length(r) - 8) }
  count(r)
}
function count(r) {
  seen[r] = 1
  if (index("," tables[r, run] ",", "," $2 ",") == 0) tables[r, run] = tables[r, run] (tables[r, run] == "" ? "" : ",") $2
  n[r, phase + 0, $1 == "write"]++
  if ($1 == "answer") waits[r, run]++
}
END {
  for (r in seen)
    print r, n[r, 0, 0] + 0, n[r, 0, 1] + 0, n[r, 1, 0] + 0, n[r, 1, 1] + 0, waits[r, 1] + 0, none(tables[r, 1]),
      n[r, 2, 0] + 0, n[r, 2, 1] + 0, waits[r, 2] + 0, none(tables[r, 2]) | "LC_ALL=C sort"
}
function none(s) { return s == "" ? "-" : s }
