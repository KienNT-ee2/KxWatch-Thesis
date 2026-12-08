class SleepMetrics(object):
    def __init__(self, tst, sol, waso, sleep_efficiency, time_in_rem=0.0, time_in_nrem=0.0,
                 tib=None, final_wake_time=0.0):
        self.tst = tst
        self.tib = tib
        self.sol = sol
        self.waso = waso
        self.sleep_efficiency = sleep_efficiency
        self.time_in_rem = time_in_rem
        self.time_in_nrem = time_in_nrem
        self.final_wake_time = final_wake_time

    @property
    def sleep_efficiency_percent(self):
        return self.sleep_efficiency * 100.0
