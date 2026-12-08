"""Configuration for the 12-point UX3405MA performance curve. No device I/O."""
from dataclasses import dataclass
from pathlib import Path
import tomllib

STOCK_TEMPERATURES = (42, 45, 50, 55, 58, 61, 64, 67, 71, 73, 75, 80)
STOCK_RPM = (1750, 2000, 2500, 2700, 2900, 3100, 3400, 3700, 4000, 4400, 5000, 5000)


@dataclass(frozen=True)
class Curve:
    points: tuple[tuple[int, int], ...]

    def module_arguments(self):
        return ['temperatures=' + ','.join(str(point[0]) for point in self.points),
                'rpm=' + ','.join(str(point[1]) for point in self.points)]

    def table(self):
        return 'Temperature    Target\n' + '\n'.join(
            f'{temperature:>6}°C    {rpm:>5} RPM' for temperature, rpm in self.points)


def load_curve(path: Path) -> Curve:
    with path.open('rb') as source:
        data = tomllib.load(source)
    if set(data) != {'performance'} or not isinstance(data['performance'], dict):
        raise ValueError('configuration must contain only a [performance] section')
    section = data['performance']
    if set(section) != {'points'}:
        raise ValueError('[performance] must contain only points')
    points = section['points']
    if not isinstance(points, list) or len(points) != 12:
        raise ValueError('provide exactly 12 [temperature, RPM] points')
    for index, point in enumerate(points):
        if not isinstance(point, list) or len(point) != 2 or any(type(v) is not int for v in point):
            raise ValueError(f'point {index + 1}: expected two integers [temperature, RPM]')
        temperature, rpm = point
        if not 30 <= temperature <= 80:
            raise ValueError(f'point {index + 1}: temperature must be between 30 and 80°C')
        if temperature > STOCK_TEMPERATURES[index]:
            raise ValueError(f'point {index + 1}: performance threshold cannot be later than stock')
        if not 1750 <= rpm <= 6200:
            raise ValueError(f'point {index + 1}: RPM must be between 1750 and 6200')
        if rpm < STOCK_RPM[index]:
            raise ValueError(f'point {index + 1}: performance target cannot be below stock')
        if index and temperature <= points[index - 1][0]:
            raise ValueError(f'point {index + 1}: temperatures must strictly increase')
        if index and rpm < points[index - 1][1]:
            raise ValueError(f'point {index + 1}: RPM must not decrease')
    if points[-1][1] < 5000:
        raise ValueError('final target must be at least the stock 5000 RPM')
    return Curve(tuple(tuple(point) for point in points))
