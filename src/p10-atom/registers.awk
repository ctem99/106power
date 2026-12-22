# awk -f registers.awk <log of atomrun>: each register with how often it is read and written, in asic_init and in the rest
# (the display engine's clock and the mode set), and the tables that use it. "waits" counts the reads that answers.tsv answers.
# 0x0004[0x2B88], a register reached through the index 0x0000 and the data register 0x0004, counts as 0x2B88 and for 0x0004;
# 0x2A48[0x009F] and 0x0034[...] stay as they are, for what they name has no address of its own.
BEGIN {
  FS = OFS = "\t"
  print "# register", "init reads", "init writes", "mode reads", "mode writes", "waits", "tables"
}
/^note\tasic_init ended/ { phase = 1 }
$1 == "read" || $1 == "answer" || $1 == "write" {
  r = $4
  if (r ~ /^0x0004\[/) { count("0x0004"); r = substr(r, 8, length(r) - 8) }
  count(r)
}
function count(r) {
  if (!(r in tables)) tables[r] = ""
  if (index("," tables[r] ",", "," $2 ",") == 0) tables[r] = tables[r] (tables[r] == "" ? "" : ",") $2
  n[r, phase + 0, $1 == "write"]++
  if ($1 == "answer") waits[r]++
}
END {
  for (r in tables)
    print r, n[r, 0, 0] + 0, n[r, 0, 1] + 0, n[r, 1, 0] + 0, n[r, 1, 1] + 0, waits[r] + 0, tables[r] | "LC_ALL=C sort"
}
