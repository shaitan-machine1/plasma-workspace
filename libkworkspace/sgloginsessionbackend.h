// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "sessionmanagementbackend.h"

// Ordinary applications use the trusted desktop service, never context authority.
class SGLoginSessionBackend final : public SessionBackend
{
    Q_OBJECT
public:
    SGLoginSessionBackend();
    SessionManagement::State state() const override;
    void shutdown() override;
    void reboot() override;
    void suspend() override;
    void hybridSuspend() override;
    void hibernate() override;
    void suspendThenHibernate() override;
    bool canShutdown() const override;
    bool canReboot() const override;
    bool canSuspend() const override;
    bool canHybridSuspend() const override { return false; }
    bool canHibernate() const override { return false; }
    bool canSuspendThenHibernate() const override { return false; }
private Q_SLOTS:
    void sleepChanged(bool preparing);
private:
    bool capability(int operation) const;
    void request(int operation);
};
