import copy
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from curve_config import load_curve

DEFAULT = Path(__file__).resolve().parents[1] / 'config/fan-curve.toml'


class Configuration(unittest.TestCase):
    def load(self, data):
        import curve_config
        with patch('curve_config.tomllib.load', return_value=data), \
             patch.object(Path, 'open'):
            return curve_config.load_curve(Path('unused'))

    def data(self):
        return {'performance': {'points': [list(p) for p in load_curve(DEFAULT).points]}}

    def test_default_and_full_table_arguments(self):
        curve = load_curve(DEFAULT)
        self.assertEqual(len(curve.points), 12)
        self.assertEqual(curve.points[-3:], ((73, 5500), (75, 6000), (80, 6200)))
        self.assertEqual(curve.module_arguments()[0], 'temperatures=42,45,50,55,58,61,64,67,71,73,75,80')
        self.assertIn('6200 RPM', curve.table())

    def test_every_point_is_editable(self):
        data = self.data()
        data['performance']['points'] = [[30 + i * 4, 1800 + i * 400] for i in range(12)]
        self.assertEqual(self.load(data).points[-1], (74, 6200))

    def test_bad_shape_unknown_keys_and_scalar_types(self):
        original = self.data()
        bad = [{}, {'quiet': {}}, {**original, 'extra': {}},
               {'performance': {'point': []}}, {'performance': {'points': []}},
               {'performance': {'points': [1] * 12}}]
        for value in (True, 40.0, '40', -1, 1000000000000):
            data = copy.deepcopy(original)
            data['performance']['points'][0][0] = value
            bad.append(data)
        for data in bad:
            with self.subTest(data=data), self.assertRaises(ValueError):
                self.load(data)

    def test_bounds_order_and_stock_final_cooling(self):
        for point, column, value in ((0, 0, 29), (11, 0, 81), (0, 0, 43), (1, 0, 42),
                                     (0, 1, 1749), (11, 1, 6201), (2, 1, 1800)):
            data = self.data()
            data['performance']['points'][point][column] = value
            with self.subTest(point=point, column=column, value=value), self.assertRaises(ValueError):
                self.load(data)
        data = self.data()
        data['performance']['points'] = [[30 + i, 4900] for i in range(12)]
        with self.assertRaises(ValueError):
            self.load(data)

    def test_check_config_needs_no_root_and_loads_no_module(self):
        import fancontrol
        with patch('sys.argv', ['fancontrol.py', '--config', str(DEFAULT), '--check-config']), \
             patch('fancontrol.os.geteuid', side_effect=AssertionError('must not check root')), \
             patch('fancontrol.subprocess.run', side_effect=AssertionError('must not load a module')), \
             patch('builtins.print') as output:
            fancontrol.main()
            self.assertIn('6200 RPM', output.call_args.args[0])

    def test_invalid_file_is_rejected_before_hardware_access(self):
        import fancontrol
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'invalid.toml'
            path.write_text('[performance]\npoints = []\n')
            with patch('sys.argv', ['fancontrol.py', '--config', str(path)]), \
                 patch('fancontrol.subprocess.run', side_effect=AssertionError('must not access hardware')), \
                 patch('sys.stderr'), self.assertRaises(SystemExit):
                fancontrol.main()

    def test_module_arguments_carry_all_configured_points(self):
        args = load_curve(DEFAULT).module_arguments()
        self.assertEqual(len(args), 2)
        self.assertTrue(args[0].startswith('temperatures='))
        self.assertTrue(args[1].startswith('rpm='))
        self.assertEqual(len(args[0].split('=', 1)[1].split(',')), 12)
        self.assertEqual(len(args[1].split('=', 1)[1].split(',')), 12)
