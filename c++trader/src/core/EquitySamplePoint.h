#pragma once

// One periodic (timestamp, equity, realized P&L) sample for the
// Dashboard's profit timeline chart. Shared by UiApp (which collects
// and draws these) and PersistenceStore (which saves/restores them
// across restarts) so neither has to depend on the other's header.
struct EquitySamplePoint {
    double ts = 0;
    double equity = 0;
    double realized_pnl = 0;
};
