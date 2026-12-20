#!/bin/bash
# Offline regression test on the private approved Toadstool East banks fixture.
# No write commands. Arguments: z3ed, fixture stem, evidence folder.
set -eu
cli=$1
base=$2
out=$3
mkdir -p "$out"
run_case() {
  local name=$1 want=$2 filter=$3 code=0
  shift 3
  "$cli" "$@" --rom="$base.sfc" --project-context="$base.yaze" --format=json >"$out/$name.json" 2>"$out/$name.log" || code=$?
  if [[ $code != "$want" ]] || ! jq -e "$filter" "$out/$name.json" >/dev/null; then
    echo "FAIL $name exit=$code"
    tail -2 "$out/$name.log"
    failures=$((failures+1))
  else
    echo "PASS $name"
  fi
}
failures=0
batch=(overworld-set-tiles --map=0x22)
bad='--changes=[{"x":3,"y":17,"after":"CAF"}]'
exception=--allow-placement-at=0x22,3,17
move=(overworld-move-sprite --screen=0x22 --phase=1 --index=5 --expect-id=0x66)
add=(overworld-add-sprite --screen=0x22 --phase=1 --id=0x66)
run_case solid 1 '.[]|.problem_count==1 and .placement_audit.blocked_count==2' "${batch[@]}" "$bad"
run_case advisory 1 '.[]|.placement_audit.new_error_count==2' "${batch[@]}" "$bad" --check-placements
run_case single 1 '.[]|.write_status=="refused"' overworld-set-tile --map=0x22 --x=3 --y=17 --tile=0xCAF
run_case intentional 0 '.[]|.placement_audit.blocked_count==0 and .placement_audit.new_error_count==2 and .verified_grid' "${batch[@]}" "$bad" "$exception"
run_case strict 1 '.[]|.placement_audit.blocked_count==2' "${batch[@]}" "$bad" "$exception" --fail-on-placement-error
run_case second 1 '.[]|.placement_audit.blocked_count==2 and .placement_audit.new_error_count==4' "${batch[@]}" '--changes=[{"x":3,"y":17,"after":"CAF"},{"x":9,"y":16,"after":"CAF"}]' "$exception"
run_case cosmetic 0 '.[]|.verified_grid and .placement_audit.new_error_count==0' "${batch[@]}" '--changes=[{"x":3,"y":17,"after":"06C"}]' --check-placements
run_case inherited 0 '.[]|.verified_grid and .placement_audit.new_error_count==0 and .placement_audit.error_count==9' overworld-set-tiles --map=0x84 '--changes=[{"x":1,"y":2,"after":"06C"}]'
run_case move_pit 1 '.placement_severity=="error"' "${move[@]}" --x=4 --y=16
run_case move_ground 0 '.placement_severity=="ok"' "${move[@]}" --x=2 --y=17
run_case add_pit 1 '.placement_severity=="error"' "${add[@]}" --x=4 --y=16
run_case add_ground 0 '.placement_severity=="ok"' "${add[@]}" --x=2 --y=17
run_case deliberate 0 '.placement_allowed==true' "${move[@]}" --x=4 --y=16 --allow-placement-at=0x22,4,16
run_case high_slot 0 '.[]|.verified_grid and .placement_audit.new_error_count==0 and .changes[0].readback=="0x0F60"' "${batch[@]}" '--changes=[{"x":3,"y":17,"after":"F60"}]' --check-placements
exit "$failures"
