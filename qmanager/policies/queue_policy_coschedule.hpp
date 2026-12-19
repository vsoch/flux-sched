/*****************************************************************************\
 * Copyright 2026 Lawrence Livermore National Security, LLC
 * (c.f. AUTHORS, NOTICE.LLNS, LICENSE)
 *
 * This file is part of the Flux resource manager framework.
 * For details, see https://github.com/flux-framework.
 *
 * SPDX-License-Identifier: LGPL-3.0
\*****************************************************************************/

#ifndef QUEUE_POLICY_COSCHEDULE_HPP
#define QUEUE_POLICY_COSCHEDULE_HPP

#include "qmanager/policies/queue_policy_bf_base.hpp"

namespace Flux {
namespace queue_manager {
namespace detail {

/* Backfill that keeps a held job in place.
 *
 * A held job is one submitted with attributes.system.hold. Under this policy
 * it is reserved every scheduling loop instead of allocated, so it keeps its
 * footprint while work packs around it, and it is allocated from the front
 * once the sched-fluxion-qmanager.release RPC clears the hold. That is what
 * a job needs when it waits on something the scheduler does not manage, such
 * as a session on a remote device that another job arranges on its behalf.
 *
 * A reservation fences its resources: running work keeps them busy, but
 * nothing new is placed on them while the held job waits, even though they
 * are unused. A job submitted with attributes.system.preemptible opts out
 * of that fence in exchange for being cancelled when a hold is released.
 * Each loop matches preemptible jobs last, in a second pass with the held
 * reservations lifted, so they fill the reserved space while every other
 * job still sees the fence. The cancellation at release is made by the
 * agent that manages the pairs (the flux-quantum jobtap plugin); this
 * policy only keeps the space open for it.
 *
 * Jobs with neither attribute are scheduled exactly as backfill schedules
 * them. No other policy acts on either attribute.
 */
template<class reapi_type>
class queue_policy_coschedule_t : public queue_policy_bf_base_t<reapi_type> {
   public:
    virtual ~queue_policy_coschedule_t ();
    queue_policy_coschedule_t ();
    queue_policy_coschedule_t (const queue_policy_coschedule_t &p) = default;
    queue_policy_coschedule_t (queue_policy_coschedule_t &&p) = default;
    queue_policy_coschedule_t &operator= (const queue_policy_coschedule_t &p) = default;
    queue_policy_coschedule_t &operator= (queue_policy_coschedule_t &&p) = default;
    int apply_params () override;
    const std::string_view policy () const override
    {
        return "coschedule";
    }

   protected:
    int next_match_iter () override;
    int handle_match_failure (flux_jobid_t jobid, int errcode) override;

   private:
    int reserve_held_job (std::shared_ptr<job_t> &job);
    int match_preemptible_job (std::shared_ptr<job_t> &job);
    int lift_held_reservations ();
    // the main pass saw at least one preemptible job and skipped it
    bool m_overlay_wanted = false;
    // matching only preemptible jobs, with the held reservations lifted
    bool m_overlay_pass = false;
};

}  // namespace detail
}  // namespace queue_manager
}  // namespace Flux

#endif  // QUEUE_POLICY_COSCHEDULE_HPP

/*
 * vi:tabstop=4 shiftwidth=4 expandtab
 */
