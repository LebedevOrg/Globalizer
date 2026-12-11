/////////////////////////////////////////////////////////////////////////////
//                                                                         //
//             LOBACHEVSKY STATE UNIVERSITY OF NIZHNY NOVGOROD             //
//                                                                         //
//                       Copyright (c) 2021 by UNN.                        //
//                          All Rights Reserved.                           //
//                                                                         //
//  File:      MPICalculationAsync.h                                       //
//                                                                         //
//  Purpose:   Header file for Async MPI calculation class                 //
//                                                                         //
//  Author(s): Lebedev I.                                                  //
//                                                                         //
/////////////////////////////////////////////////////////////////////////////

/**
 * \file MPICalculationAsync.h
 *
 * \authors Лебедев И.
 * \date 2021
 * \copyright ННГУ им. Н.И. Лобачевского
 *
 * \brief Объявление класса #MPICalculationAsync для асинхронных MPI вычислений
 */

#ifndef __MPI_CALCULATION_ASYNC_H__
#define __MPI_CALCULATION_ASYNC_H__

#include "Calculation.h"

 /**
  * \brief Реализация вычислителя с использованием технологии MPI (асинхронный режим).
  *
  * Главный процесс отправляет по одной задаче каждому рабочему процессу.
  * Как только какой-либо рабочий завершает задачу, он отправляет результат,
  * и главный процесс немедленно отправляет ему новую задачу, не дожидаясь остальных.
  */
class MPICalculationAsync : public Calculation
{
protected:
    /// Флаг, указывающий, что это первый запуск вычислений.
    bool isFirst = true;

    /// Вектор для хранения указателей на отправленные на вычисление испытания.
    std::vector<Trial*> vecTrials;

    /// MPI-номер потомка, закончившего решение выделенной задачи
    int ChildNumRecv = 0;

    /// "Внутренний" номер потомка среди всех потомков данного процесса
    int ChildNum = 0;

    /// Число координат точки, которыми обмениваются с рабочими процессами (Task::GetTransferPointSize
    /// последнего вычислителя; 0 - parameters.Dimension) - для AsyncFinilize
    static int transferPointSize;

    /// Заданий в работе у рабочих процессов (отправлено и ещё не получено) - их результаты
    /// собирает AsyncFinilize
    static int inFlight;

    /// Испытания в работе по MPI-рангу рабочего процесса (0 - задания нет): их точки метод не
    /// выдаёт повторно (PendingTrials), их результаты AsyncFinilize записывает в сами испытания
    static std::vector<Trial*> pending;

    /// Число функций задачи последнего вычислителя - индекс испытания в AsyncFinilize
    static int numOfFunc;

    /// Запоминает испытание trial, отправленное рабочему процессу child
    static void SetPending(int child, Trial* trial);

    /// Отправляет рабочему процессу child точку задачи для испытания trial (Task::TransformPoint)
    void SendPoint(Trial* trial, int child);

    /**
     * \brief Первоначальная рассылка задач всем рабочим процессам.
     */
    void FirstStartCalculate(InformationForCalculation& inputSet, TResultForCalculation& outputSet);
    /**
     * \brief Отправка новой задачи освободившемуся процессу.
     */
    void StartCalculate(InformationForCalculation& inputSet, TResultForCalculation& outputSet);
    /**
     * \brief Ожидание и получение результата от любого из рабочих процессов.
     */
    void RecieveCalculatedFunctional();

public:
    /**
     * \brief Вычисляет все испытания inputSet на рабочих процессах и ждёт все результаты
     * (пакетами по числу рабочих процессов) - для первой итерации со стартовой точкой
     * (Method::FirstIteration), где нужны значения всех точек сразу. Заданий в работе до и после
     * вызова нет; следующая итерация начинается обычной асинхронной рассылкой.
     * \return false, если рабочих процессов нет (вызывающий считает точки сам)
     */
    bool CalculateAll(InformationForCalculation& inputSet, TResultForCalculation& outputSet);

    /**
     * \brief Статический метод для корректного завершения работы.
     *
     * Собирает оставшиеся в работе результаты перед выходом. keep = true - значения и индекс
     * записываются в сами испытания (они ещё в поисковой информации метода), и испытания
     * возвращаются: метод учитывает их (Method::ProcessAsyncResults) - прежде результаты
     * последних заданий решения отбрасывались. keep = false - только принять (испытания
     * могли принадлежать прежнему решению).
     */
    static std::vector<Trial*> AsyncFinilize(bool keep = false);

    /// Испытания, которые сейчас считают рабочие процессы
    static std::vector<Trial*> PendingTrials();
    /**
     * \brief Конструктор.
     * \param _pTask Ссылка на объект задачи.
     */
    MPICalculationAsync(Task& _pTask) : Calculation(_pTask)
    {
    }

    /**
     * \brief Выполняет вычисления для набора испытаний в асинхронном режиме.
     * \param[in] inputSet Входные данные.
     * \param[out] outputSet Выходные данные.
     */
    virtual void Calculate(InformationForCalculation& inputSet, TResultForCalculation& outputSet);
};

#endif
// - end of file ----------------------------------------------------------------------------------