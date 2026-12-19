/*****************************************************************************\
 * Copyright 2026 Lawrence Livermore National Security, LLC
 * (c.f. AUTHORS, NOTICE.LLNS, LICENSE)
 *
 * This file is part of the Flux resource manager framework.
 * For details, see https://github.com/flux-framework.
 *
 * SPDX-License-Identifier: LGPL-3.0
\*****************************************************************************/

#ifndef QUEUE_POLICY_COSCHEDULE_IMPL_HPP
#define QUEUE_POLICY_COSCHEDULE_IMPL_HPP

#include "resource/policies/base/match_op.h"

#include "qmanager/policies/queue_policy_coschedule.hpp"
#include "qmanager/policies/queue_policy_bf_base_impl.hpp"

namespace Flux {
namespace queue_manager {
namespace detail {

template<class reapi_type>
queue_policy_coschedule_t<reapi_type>::~queue_policy_coschedule_t ()
{
}

template<class reapi_type>
int queue_policy_coschedule_t<reapi_type>::apply_params ()
{
    return queue_policy_base_t::apply_params ();
}

template<class reapi_type>
queue_policy_coschedule_t<reapi_type>::queue_policy_coschedule_t ()
{
    // one reservation, as easy has. A held job is reserved on every loop
    // and a deeper window would only block more space for longer.
    queue_policy_bf_base_t<reapi_type>::m_reservation_depth = 1;
}

/* Reserve a held job instead of matching it. The reservation is cancelled
 * at the top of the next loop with the other reservations and made again,
 * so it blocks the space for one loop at a time. When the hold is cleared
 * the job is matched as any other and allocates from the front.
 */
template<class reapi_type>
int queue_policy_coschedule_t<reapi_type>::reserve_held_job (std::shared_ptr<job_t> &job)
{
    using bf = queue_policy_bf_base_t<reapi_type>;
    json_t *spec = nullptr;
    json_t *arr = nullptr;
    json_error_t err;
    int rc;

    if (!(spec = json_loads (job->jobspec.c_str (), 0, &err))) {
        errno = ENOMEM;
        return -1;
    }
    if (!(arr = json_pack ("[{s:I s:o}]",
                           "jobid",
                           static_cast<json_int_t> (job->id),
                           "jobspec",
                           spec))) {
        json_decref (spec);
        errno = ENOMEM;
        return -1;
    }
    rc = reapi_type::match_allocate_multi (bf::m_handle, match_op_t::MATCH_RESERVE, arr, this);
    json_decref (arr);
    return rc;
}

/* Allocate only: a preemptible job runs now, in the space the lifted
 * reservations fenced, or stays pending. It must not leave a reservation
 * of its own standing in the space it is meant to fill, so m_try_reserve
 * is cleared for the failure path as well.
 */
template<class reapi_type>
int queue_policy_coschedule_t<reapi_type>::match_preemptible_job (std::shared_ptr<job_t> &job)
{
    using bf = queue_policy_bf_base_t<reapi_type>;
    json_t *spec = nullptr;
    json_t *arr = nullptr;
    json_error_t err;
    int rc;

    bf::m_try_reserve = false;
    if (!(spec = json_loads (job->jobspec.c_str (), 0, &err))) {
        errno = ENOMEM;
        return -1;
    }
    if (!(arr = json_pack ("[{s:I s:o}]",
                           "jobid",
                           static_cast<json_int_t> (job->id),
                           "jobspec",
                           spec))) {
        json_decref (spec);
        errno = ENOMEM;
        return -1;
    }
    rc = reapi_type::match_allocate_multi (bf::m_handle, match_op_t::MATCH_ALLOCATE, arr, this);
    json_decref (arr);
    return rc;
}

/* Cancel the reservations held jobs got earlier in this loop, so the
 * overlay pass can allocate preemptible jobs into the fenced space. The
 * held jobs are reserved again at the front of the next loop.
 */
template<class reapi_type>
int queue_policy_coschedule_t<reapi_type>::lift_held_reservations ()
{
    using bf = queue_policy_bf_base_t<reapi_type>;
    auto iter = bf::m_reserved.begin ();
    while (iter != bf::m_reserved.end ()) {
        auto job_it = queue_policy_base_t::m_jobs.find (iter->second);
        if (job_it != queue_policy_base_t::m_jobs.end () && job_it->second->hold) {
            if (reapi_type::cancel (bf::m_handle, iter->second, false) < 0)
                return -1;
            iter = bf::m_reserved.erase (iter);
        } else {
            ++iter;
        }
    }
    return 0;
}

/* A released job that cannot be placed yet is a barrier. Between the
 * release and the preemption that clears its space, it can often neither
 * allocate (preemptible jobs sit on the resources) nor reserve (an
 * occupant without a time limit leaves no future instant to reserve at),
 * and the backfill base would drop it to the blocked list and hand its
 * space to whatever comes next. Instead it stays pending and the loop
 * ends below it, so the space preemption frees a moment later is still
 * there when it is. The queue below a barrier waits the few seconds a
 * release takes, which is the guarantee the pair was admitted under.
 */
template<class reapi_type>
int queue_policy_coschedule_t<reapi_type>::handle_match_failure (flux_jobid_t jobid, int errcode)
{
    using bf = queue_policy_bf_base_t<reapi_type>;

    if (errcode == EBUSY && bf::m_in_progress_iter != queue_policy_base_t::m_pending.end ()) {
        auto job_it = queue_policy_base_t::m_jobs.find (bf::m_in_progress_iter->second);
        if (job_it != queue_policy_base_t::m_jobs.end ()) {
            auto &job = job_it->second;
            if (job->hold) {
                // A held job that cannot even be reserved stays pending:
                // an occupant with no time limit leaves no instant to
                // reserve at, and the backfill base would extract the job
                // to the blocked list, where the fence is gone and the
                // release could not place it from the front. The fence is
                // simply absent until such an occupant ends, which is one
                // reason preemptible jobs should carry time limits.
                bf::m_try_reserve = false;
            } else if (job->hold_released) {
                // stay pending, never blocked
                bf::m_try_reserve = false;
                // no overlay below a barrier: a preemptible job placed
                // now would only be preempted for this job moments later
                m_overlay_wanted = false;
                // drain the loop, as cancel_sched_loop does
                bf::m_scheduled_cnt = queue_policy_base_t::m_queue_depth;
            }
        }
    }
    return bf::handle_match_failure (jobid, errcode);
}

/* Each loop runs in two passes. The main pass reserves held jobs, matches
 * ordinary jobs against those reservations, and skips preemptible jobs.
 * When it reaches the end and preemptible jobs were skipped, the held
 * reservations are lifted and the overlay pass matches only preemptible
 * jobs, so they fill the reserved space that ordinary jobs are fenced out
 * of. Lifting is safe because matching only happens inside a loop and
 * every loop reserves its held jobs, the highest priority there is,
 * before anything else is matched.
 *
 * Preemption for a cleared hold does not live here yet. When the hold is
 * cleared and preemptible jobs sit on the space, the released job cannot
 * be matched, and the flux-quantum jobtap plugin cancels them for the
 * shortfall after a short settle. The long term home for that decision is
 * this policy, which knows the exact overlap.
 */
template<class reapi_type>
int queue_policy_coschedule_t<reapi_type>::next_match_iter ()
{
    using bf = queue_policy_bf_base_t<reapi_type>;

    if (bf::m_scheduled_cnt >= queue_policy_base_t::m_queue_depth) {
        // let the base end the loop
        m_overlay_pass = false;
        m_overlay_wanted = false;
        return bf::next_match_iter ();
    }
    while (bf::m_in_progress_iter != queue_policy_base_t::m_pending.end ()) {
        auto job_it = queue_policy_base_t::m_jobs.find (bf::m_in_progress_iter->second);
        if (job_it == queue_policy_base_t::m_jobs.end ())
            // missing from the job table; the base path reports it
            return bf::next_match_iter ();
        auto &job = job_it->second;
        if (m_overlay_pass) {
            if (job->preemptible)
                return match_preemptible_job (job);
            ++bf::m_in_progress_iter;
            continue;
        }
        if (job->preemptible) {
            // skipped now, matched in the overlay pass
            m_overlay_wanted = true;
            ++bf::m_in_progress_iter;
            continue;
        }
        if (job->hold)
            return reserve_held_job (job);
        return bf::next_match_iter ();
    }
    if (!m_overlay_pass && m_overlay_wanted) {
        m_overlay_wanted = false;
        m_overlay_pass = true;
        if (lift_held_reservations () < 0)
            return -1;
        bf::m_in_progress_iter = queue_policy_base_t::m_pending.begin ();
        return next_match_iter ();
    }
    // end of the queue: the base cleans up the loop
    m_overlay_pass = false;
    return bf::next_match_iter ();
}

}  // namespace detail
}  // namespace queue_manager
}  // namespace Flux

#endif  // QUEUE_POLICY_COSCHEDULE_IMPL_HPP

/*
 * vi:tabstop=4 shiftwidth=4 expandtab
 */
