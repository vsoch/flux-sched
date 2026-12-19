#!/bin/sh

test_description='Test the preemptible overlay under the coschedule policy

A held job reservation fences its resources: nothing new is placed on
them while it waits. A job submitted with attributes.system.preemptible
opts out of the fence and is allocated on the reserved space, in exchange
for being cancelled when the hold is released (the cancellation itself is
made by the agent managing the pairs, so here it is a plain cancel).

With time limits the fence is a reservation, remade each loop. Once an
overlay occupant sits on the space the reservation lands at the occupant
end, so ordinary work short enough to finish before it may still
backfill beside the occupant, as backfill always could around a
reservation; work that would overlap it stays fenced out. Without time
limits there is no instant to reserve at, so the held job keeps its
place in the pending queue with no fence, and once released it is a
barrier: it stays pending and nothing below it is matched until the
space it needs is cleared.
'

. `dirname $0`/sharness.sh

hwloc_basepath=`readlink -e ${SHARNESS_TEST_SRCDIR}/data/hwloc-data`
# 1 broker: 1 node, 2 sockets, 16 cores (8 per socket)
excl_1N1B="${hwloc_basepath}/001N/exclusive/01-brokers"

export FLUX_SCHED_MODULE=none
test_under_flux 1

# Release a held job. Args: <jobid>
qmanager_release() {
	flux python -c "
import flux, sys
h = flux.Flux()
h.rpc('sched-fluxion-qmanager.release',
      {'id': int(sys.argv[1])}).get()
" "$(flux job id --to=dec $1)"
}

test_expect_success 'load test resources' '
	load_test_resources ${excl_1N1B}
'

test_expect_success 'load fluxion with the coschedule policy' '
	load_resource prune-filters=ALL:core subsystems=containment policy=low &&
	load_qmanager_sync queue-policy=coschedule
'

test_expect_success 'a held job is reserved, 14 of 16 cores' '
	held=$(flux submit --setattr=system.hold=1 -t30m -n14 sleep 300) &&
	echo $held >held.jobid &&
	test_must_fail flux job wait-event -t 3 $held alloc &&
	test "$(flux jobs -no {state} $held)" = "SCHED"
'

test_expect_success 'an ordinary job needing reserved space stays fenced out' '
	fenced=$(flux submit -t40m -n4 sleep 300) &&
	echo $fenced >fenced.jobid &&
	test_must_fail flux job wait-event -t 3 $fenced alloc &&
	test "$(flux jobs -no {state} $fenced)" = "SCHED"
'

test_expect_success 'a preemptible job of the same shape runs on the reserved space' '
	filler=$(flux submit --setattr=system.preemptible=1 -t30m -n4 sleep 300) &&
	echo $filler >filler.jobid &&
	flux job wait-event -t 10 $filler alloc
'

test_expect_success 'the fence persists behind the occupant for overlapping work' '
	flux run -t1m -n1 sleep 0 &&
	test "$(flux jobs -no {state} $(cat fenced.jobid))" = "SCHED"
'

test_expect_success 'a job both held and preemptible is held' '
	both=$(flux submit --setattr=system.hold=1 \
		--setattr=system.preemptible=1 -t30m -n1 sleep 300) &&
	test_must_fail flux job wait-event -t 3 $both alloc &&
	flux cancel $both &&
	flux job wait-event -t 30 $both clean
'

test_expect_success 'the released job cannot start while the occupant runs' '
	held=$(cat held.jobid) &&
	qmanager_release $held &&
	test_must_fail flux job wait-event -t 3 $held alloc &&
	test "$(flux jobs -no {state} $held)" = "SCHED"
'

test_expect_success 'cancelling the occupant lets the released job start' '
	flux cancel $(cat filler.jobid) &&
	flux job wait-event -t 30 $(cat held.jobid) alloc
'

test_expect_success 'drain the first round' '
	flux cancel --all &&
	flux queue idle
'

# the same story with no time limits: no instant to reserve at, so the
# fence is a barrier once the job is released

test_expect_success 'a held job with an unbounded occupant stays pending' '
	held2=$(flux submit --setattr=system.hold=1 -n14 sleep 300) &&
	echo $held2 >held2.jobid &&
	test_must_fail flux job wait-event -t 3 $held2 alloc &&
	filler2=$(flux submit --setattr=system.preemptible=1 -n4 sleep 300) &&
	echo $filler2 >filler2.jobid &&
	flux job wait-event -t 10 $filler2 alloc &&
	flux run -n1 sleep 0 &&
	test "$(flux jobs -no {state} $held2)" = "SCHED"
'

test_expect_success 'released, it is a barrier: free cores are not handed out below it' '
	held2=$(cat held2.jobid) &&
	qmanager_release $held2 &&
	test_must_fail flux job wait-event -t 3 $held2 alloc &&
	below=$(flux submit -n1 sleep 300) &&
	echo $below >below.jobid &&
	test_must_fail flux job wait-event -t 3 $below alloc
'

test_expect_success 'clearing the occupant starts the released job, then the one below' '
	flux cancel $(cat filler2.jobid) &&
	flux job wait-event -t 30 $(cat held2.jobid) alloc &&
	flux job wait-event -t 30 $(cat below.jobid) alloc
'

test_expect_success 'with no hold standing a preemptible job is ordinary' '
	flux cancel --all &&
	flux queue idle &&
	plain=$(flux submit --setattr=system.preemptible=1 -n1 sleep 0) &&
	flux job wait-event -t 30 $plain clean
'

test_expect_success 'clean up' '
	flux cancel --all &&
	flux queue idle
'

test_expect_success 'remove fluxion modules' '
	remove_qmanager &&
	remove_resource
'

test_done
