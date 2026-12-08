import unittest
from pathlib import Path
from fancontrol import decide, throttle_delta


class ServiceLifecycle(unittest.TestCase):
    def state(self, phase='ready', active=False, error=0):
        return dict(phase=phase, active=active, error=error)

    def test_only_performance_starts_or_renews(self):
        self.assertEqual(decide('performance', self.state()), b'shift')
        self.assertEqual(decide('performance', self.state('active', True)), b'renew')
        for profile in ('quiet', 'balanced'):
            self.assertIsNone(decide(profile, self.state()))
            self.assertIsNone(decide(profile, self.state('active', True)))

    def test_resume_and_return_to_performance_reapply(self):
        for phase in ('restored', 'profile_changed'):
            self.assertEqual(decide('performance', self.state(phase)), b'shift')

    def test_transport_or_restoration_failure_is_not_retried(self):
        for state in (self.state('restored', error=-110), self.state('restore_failed')):
            with self.assertRaises(RuntimeError):
                decide('performance', state)

    def test_unknown_inactive_phase_stops(self):
        with self.assertRaises(RuntimeError):
            decide('performance', self.state('precondition_failed'))

    def test_throttle_counts_are_not_summed_or_reset_as_negative(self):
        self.assertEqual(throttle_delta({'cpu0/count': 3, 'cpu1/count': 3, 'reset': 8},
                                        {'cpu0/count': 5, 'cpu1/count': 5, 'reset': 0}),
                         {'cpu0/count': 2, 'cpu1/count': 2})

    def test_profile_snapshot_is_read_only_and_requires_driver_confirmation(self):
        from unittest.mock import patch
        import fancontrol
        snapshot = {
            'profile_snapshot': True, 'context': [2, 133, 128, 2],
            'thresholds': [42] * 12, 'hysteresis': [3] * 12,
            'targets': [2900] * 24, 'sensor': 86, 'step': 11,
            'speed': 2900, 'pwm': 88, 'table_target': 2900,
        }
        with patch('fancontrol.os.write') as write, \
             patch('fancontrol.status', return_value=snapshot):
            self.assertEqual(fancontrol.read_profile_snapshot(9), snapshot)
            write.assert_called_once_with(9, b'probe')
        with patch('fancontrol.os.write'), patch('fancontrol.status', return_value={'phase': 'ready'}):
            with self.assertRaisesRegex(RuntimeError, 'profile snapshot failed'):
                fancontrol.read_profile_snapshot(9)
        malformed = dict(snapshot, targets=[2900] * 23)
        self.assertFalse(fancontrol.valid_profile_snapshot(malformed))
        malformed = dict(snapshot, context=[2, 133, 128, True])
        self.assertFalse(fancontrol.valid_profile_snapshot(malformed))


class ModuleLoading(unittest.TestCase):
    def test_installed_service_uses_kernel_module_lookup(self):
        from unittest.mock import patch
        import fancontrol
        config = Path(__file__).resolve().parents[1] / 'config/fan-curve.toml'
        with patch('sys.argv', ['fancontrol.py', '--installed', '--config', str(config)]), \
             patch('fancontrol.os.geteuid', return_value=0), \
             patch('fancontrol.Path.exists', return_value=False), \
             patch('fancontrol.signal.signal'), \
             patch('fancontrol.subprocess.run', side_effect=RuntimeError('stop before hardware')) as run:
            with self.assertRaisesRegex(RuntimeError, 'stop before hardware'):
                fancontrol.main()
            self.assertEqual(run.call_args.args[0][:2], ['modprobe', 'ux3405_fan_curve'])
            self.assertEqual(len(run.call_args.args[0]), 4)
            self.assertEqual(run.call_args.args[0][2].count(',') + 1, 12)
            self.assertEqual(run.call_args.args[0][3].count(',') + 1, 12)

    def test_foreground_service_uses_explicit_local_build(self):
        from unittest.mock import patch
        import fancontrol
        with patch('sys.argv', ['fancontrol.py', '--module', '/tmp/custom.ko']), \
             patch('fancontrol.os.geteuid', return_value=0), \
             patch('fancontrol.Path.exists', return_value=False), \
             patch('fancontrol.signal.signal'), \
             patch('fancontrol.subprocess.run', side_effect=RuntimeError('stop before hardware')) as run:
            with self.assertRaisesRegex(RuntimeError, 'stop before hardware'):
                fancontrol.main()
            self.assertEqual(run.call_args.args[0][:2], ['insmod', '/tmp/custom.ko'])
            self.assertEqual(len(run.call_args.args[0]), 4)

    def test_capture_mode_loads_reads_and_unloads_without_starting_loop(self):
        from unittest.mock import patch
        import fancontrol
        config = Path(__file__).resolve().parents[1] / 'config/fan-curve.toml'
        with patch('sys.argv', ['fancontrol.py', '--module', '/tmp/custom.ko',
                                '--config', str(config), '--capture-profile']), \
             patch('fancontrol.os.geteuid', return_value=0), \
             patch('fancontrol.Path.exists', return_value=False), \
             patch('fancontrol.subprocess.run') as run, \
             patch('fancontrol.os.open', return_value=17), \
             patch('fancontrol.os.close') as close, \
             patch('fancontrol.PROFILE') as profile, \
             patch('fancontrol.read_profile_snapshot', return_value={'profile_snapshot': True}), \
             patch('builtins.print') as output:
            profile.read_text.return_value = 'balanced'
            fancontrol.main()
            self.assertEqual(run.call_args_list[0].args[0][:2], ['insmod', '/tmp/custom.ko'])
            self.assertEqual(run.call_args_list[1].args[0], ['rmmod', 'ux3405_fan_curve'])
            close.assert_called_once_with(17)
            self.assertIn('balanced', output.call_args.args[0])
